// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests dcfs itself answers for write(2)s through a passthrough open
// (F3199), by the daemon's counters file (guest/daemon_costs.h): 4 KiB
// appends, 4 KiB rewrites with and without a stat between them, and one write
// of 1 MiB. The kernel writes the backing file itself, so what is left is what
// it asks before a write.
#include <fcntl.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr size_t kBlock = 4096;
constexpr size_t kMany = 256;
constexpr size_t kMiB = size_t{1} << 20;

struct Writes {
  std::string_view name;
  size_t count = 0;
  size_t size = 0;
  // Each at the end of the file, else each at its start.
  bool append = false;
  // A stat of the file after each.
  bool stat = false;
};

constexpr Writes kCases[] = {
    {.name = "no_write"},
    {.name = "one_small", .count = 1, .size = kBlock},
    {.name = "appends", .count = kMany, .size = kBlock, .append = true},
    {.name = "rewrites", .count = kMany, .size = kBlock},
    {.name = "rewrites_with_stat",
     .count = kMany,
     .size = kBlock,
     .stat = true},
    {.name = "one_mib", .count = 1, .size = kMiB},
    {.name = "two_mib", .count = 1, .size = 2 * kMiB},
};

absl::Status Write(const FileDescriptor &fd, const std::string &path,
                   const Writes &writes) {
  std::string data(writes.size, 'x');
  for (size_t i = 0; i < writes.count; ++i) {
    off_t at = writes.append ? static_cast<off_t>(i * writes.size) : 0;
    ASSIGN_OR_RETURN(size_t n, BackingPwrite(fd, data.data(), data.size(), at));
    if (n != data.size()) {
      return InternalErrorBuilder() << "wrote " << n << " of " << data.size();
    }
    if (writes.stat) RETURN_IF_ERROR(syscalls::stat(path).status());
  }
  return absl::OkStatus();
}

// The requests in `costs`, as " OP=count" each. Every window has one FLUSH,
// with no write too: it is the reading's own, whose child closes its copy of
// the file's descriptor.
std::string Requests(const Costs &costs) {
  std::string text;
  for (const auto &[name, count] : WithoutForgets(costs)) {
    if (name != kBackingCalls) absl::StrAppend(&text, " ", name, "=", count);
  }
  return text;
}

// The requests of each of kCases through a dcfs of its own over `source`, a
// line each; `name` names its mount, cache and counters.
absl::StatusOr<std::string> RequestsOver(std::string_view name,
                                         const std::string &source) {
  std::string mnt = absl::StrCat("/mnt/", name);
  std::string cache = absl::StrCat("/tmp/cache_", name);
  std::string counters = absl::StrCat("/tmp/counters_", name);
  RETURN_IF_ERROR(Mkdir(mnt));
  RETURN_IF_ERROR(Mkdir(cache));
  RETURN_IF_ERROR(CountInto(counters));
  for (const Writes &writes : kCases) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(source, "/", writes.name), ""));
  }
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                   StartDcfsMount({.source = source,
                                   .mountpoint = mnt,
                                   .cache_db = absl::StrCat(cache, "/db")}));
  ASSIGN_OR_RETURN(pid_t pid, mount->Running());
  DaemonCounters daemon = {.counters = counters, .mount = mnt, .pid = pid};
  std::string seen;
  for (const Writes &writes : kCases) {
    std::string path = absl::StrCat(mnt, "/", writes.name);
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
    ASSIGN_OR_RETURN(Costs costs,
                     CostsOf(daemon, [&] { return Write(fd, path, writes); }));
    absl::StrAppend(&seen, writes.name, ":", Requests(costs), "\n");
  }
  RETURN_IF_ERROR(mount->Unmount());
  return seen;
}

TEST(DcfsPassthroughWriteRequestsTest, WhatAWriteAsksOfDcfs) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  EXPECT_THAT(
      RequestsOver("passthrough", source),
      IsOkAndHolds("no_write: request.FLUSH=1\n"
                   "one_small: request.FLUSH=1 request.GETXATTR=1\n"
                   "appends: request.FLUSH=1 request.GETXATTR=1\n"
                   "rewrites: request.FLUSH=1 request.GETXATTR=1\n"
                   "rewrites_with_stat: request.FLUSH=1 request.GETATTR=256 "
                   "request.GETXATTR=256\n"
                   "one_mib: request.FLUSH=1 request.GETXATTR=1\n"
                   "two_mib: request.FLUSH=1 request.GETXATTR=1\n"));
}

// An overlayfs over an overlayfs gets no passthrough
// (guest/stacked_backing_test.cc), so dcfs serves the writes: 1 MiB in as many
// WRITEs as dcfs's max_write makes of it.
TEST(DcfsPassthroughWriteRequestsTest, WhatAWriteThatDcfsServesAsks) {
  std::string root = absl::StrCat(TestTmp(), "/stack");
  std::string base = absl::StrCat(root, "/base");
  ASSERT_THAT(Mkdir(root), IsOk());
  ASSERT_THAT(Mkdir(base), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string one, Overlay(root, "one", base));
  ASSERT_OK_AND_ASSIGN(std::string two, Overlay(root, "two", one));
  EXPECT_THAT(
      RequestsOver("served", two),
      IsOkAndHolds(
          "no_write: request.FLUSH=1\n"
          "one_small: request.FLUSH=1 request.GETXATTR=1 request.WRITE=1\n"
          "appends: request.FLUSH=1 request.GETXATTR=1 request.WRITE=256\n"
          "rewrites: request.FLUSH=1 request.GETXATTR=1 request.WRITE=256\n"
          "rewrites_with_stat: request.FLUSH=1 request.GETATTR=256 "
          "request.GETXATTR=256 request.WRITE=256\n"
          "one_mib: request.FLUSH=1 request.GETXATTR=1 request.WRITE=1\n"
          "two_mib: request.FLUSH=1 request.GETXATTR=1 request.WRITE=2\n"));
}

}  // namespace
}  // namespace dcfs
