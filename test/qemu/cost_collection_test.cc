// SPDX-License-Identifier: MIT
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::HasSubstr;
constexpr char kInstance[] = "/sys/kernel/tracing/instances/dcfs_cost";
constexpr char kHelper[] = "/test/data/cost_attribution";

absl::Status CheckTraceStats(std::string_view stats) {
  // Documentation/trace/ftrace.rst: per_cpu/cpu*/stats loss counters.
  absl::flat_hash_set<std::string_view> required = {"overrun", "commit overrun",
                                                    "dropped events"};
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    const auto key = absl::StripAsciiWhitespace(line.substr(0, colon));
    if (!required.erase(key)) continue;
    uint64_t value = 0;
    if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(line.substr(colon + 1)),
                          &value))
      return dcfs::InvalidArgumentErrorBuilder() << "invalid ring loss counter";
    if (value != 0)
      return absl::StatusBuilder(absl::StatusCode::kDataLoss) << "ring overran";
  }
  if (!required.empty())
    return dcfs::InvalidArgumentErrorBuilder() << "missing ring loss counters";
  return absl::OkStatus();
}

TEST(CostCollectionGuestTest, ReadsRingLossCounters) {
  constexpr std::string_view kClean =
      "entries: 123\noverrun: 0\ncommit overrun: 0\ndropped events: 0\n";
  EXPECT_THAT(CheckTraceStats(kClean), IsOk());
  for (std::string_view invalid : {"overrun: 0", "overrun: invalid"})
    EXPECT_THAT(CheckTraceStats(invalid),
                absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view field : {"overrun", "commit overrun", "dropped events"})
    EXPECT_THAT(CheckTraceStats(absl::StrCat(field, ": 1\n", kClean)),
                absl_testing::StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostCollectionGuestTest, OrdinaryDiskGuestHasNoAttribution) {
  const char *cgroup = std::getenv("COST_CGROUP");
  ASSERT_NE(cgroup, nullptr);
  EXPECT_THAT(dcfs::testonly::RunCommand(
                  {"/bin/cost_report", "counts", cgroup, "", ""}),
              IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand(
                  {"/bin/cost_report", "report", cgroup, "", "", "0 0 0 0 0"}),
              IsOk());
  EXPECT_THAT(
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/bin/cost_attribution")
          .status(),
      absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kInstance).status(),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
          .status(),
      absl_testing::StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(auto mounts,
                       dcfs::testonly::ReadFileToString("/proc/mounts"));
  EXPECT_FALSE(absl::StrContains(mounts, " tracefs "));
}

TEST(CostCollectionGuestTest, DuplicateAndStaleStartsFail) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  const std::vector<std::string> start = {
      kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
      absl::StrCat(st.st_ino)};
  ASSERT_THAT(dcfs::testonly::RunCommand(start), IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto stale,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock",
                            O_WRONLY | O_CREAT | O_EXCL, 0600));
  EXPECT_THAT(dcfs::testonly::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(dcfs::backing::Unlinkat(dcfs::DirFd::Cwd(),
                                      "/tmp/cost-attribution.sock", 0),
              IsOk());
}

TEST(CostCollectionGuestTest, FailedStartCleansUpBeforeAnotherStart) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  device = std::string(absl::StripAsciiWhitespace(device));
  for (const bool early : {true, false}) {
    // Invalid cgroup fails after mount; invalid buffer size fails after both
    // probes and the instance exist. These are real command validation paths.
    EXPECT_THAT(
        dcfs::testonly::RunCommand({kHelper, "start", device,
                                    early ? "invalid" : absl::StrCat(st.st_ino),
                                    early ? "1" : "invalid"}),
        absl_testing::StatusIs(absl::StatusCode::kInternal));
    ASSERT_THAT(
        dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
            .status(),
        absl_testing::StatusIs(absl::StatusCode::kNotFound));
    EXPECT_THAT(dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kInstance).status(),
                absl_testing::StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "start", device, absl::StrCat(st.st_ino)}),
                IsOk());
    ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  }
}

void WriteControl(const std::string &path, const std::string &value) {
  ASSERT_OK_AND_ASSIGN(
      auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), path, O_WRONLY));
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::backing::Write(fd, value.data(), value.size()));
  ASSERT_EQ(n, value.size());
}

TEST(CostCollectionGuestTest, ReportsNamedAndUnnamedFileReads) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  std::string root = std::getenv("TEST_TMPDIR");
  std::string page(4096, 'r');
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::backing::Openat(dcfs::DirFd::Cwd(), absl::StrCat(root, "/", name),
                              O_RDWR | O_CREAT | O_TRUNC, 0600));
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::backing::Write(fd, page.data(), page.size()));
    ASSERT_EQ(n, page.size());
    ASSERT_THAT(dcfs::backing::Fsync(fd), IsOk());
  }
  // Open before collection so the probe sees the inode but no basename.
  ASSERT_OK_AND_ASSIGN(
      auto unnamed,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(),
                            absl::StrCat(root, "/unnamed-read"), O_RDONLY));
  WriteControl("/proc/sys/vm/drop_caches", "3");
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino)}),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto named,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(),
                            absl::StrCat(root, "/named-read"), O_RDONLY));
  for (const auto *fd : {&named, &unnamed}) {
    ASSERT_OK_AND_ASSIGN(
        auto n, dcfs::backing::Pread(*fd, page.data(), page.size(), 0));
    EXPECT_EQ(n, page.size());
  }
  ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto report, dcfs::testonly::ReadFileToString("/tmp/cost-file-reads"));
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(auto info,
                         dcfs::backing::Fstatat(dcfs::DirFd::Cwd(),
                                                absl::StrCat(root, "/", name)));
    std::string identity =
        absl::StrCat("file=", major(info.st_dev), ":", minor(info.st_dev), "/",
                     info.st_ino, "/");
    EXPECT_THAT(
        absl::StrSplit(report, '\n'),
        Contains(AllOf(HasSubstr(identity),
                       HasSubstr(absl::StrCat(
                           "/", name == "named-read" ? name : "<unknown>",
                           " bytes=4096 count=1")))));
  }
}

TEST(CostCollectionGuestTest, StalledReaderAndMinimumBufferPreserveCount) {
  const char *cgroup = std::getenv("COST_CGROUP");
  ASSERT_NE(cgroup, nullptr);
  ASSERT_OK_AND_ASSIGN(auto st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), cgroup));
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  device = std::string(absl::StripAsciiWhitespace(device));
  // ftrace.rst buffer_size_kb: 1 requests the minimum sub-buffer allocation.
  // No trace reader is ever opened. Enabling bio events deliberately fills
  // the tiny ring, while BPF maps must continue counting independently.
  for (const std::string size : {"8192", "1"}) {
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "start", device, absl::StrCat(st.st_ino), size}),
                IsOk());
    WriteControl(absl::StrCat(kInstance, "/events/dcfs_cost/bio_queue/enable"),
                 "1");
    const std::string path =
        absl::StrCat(std::getenv("TEST_TMPDIR"), "/buffer-", size, "-shm");
    ASSERT_OK_AND_ASSIGN(
        auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), path,
                                       O_RDWR | O_CREAT | O_TRUNC, 0600));
    // Repeated page-zero writeback, the budget's original regression.
    const std::string page(4096, 'x');
    for (int i = 0; i < 128; ++i) {
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::backing::Pwrite(fd, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      ASSERT_THAT(dcfs::backing::Fsync(fd), IsOk());
    }
    for (const std::string name :
         {"db", "db-wal", "db-shm-suffix", "odd\n\xff-shm-suffix"}) {
      ASSERT_OK_AND_ASSIGN(
          auto counted, dcfs::backing::Openat(
                            dcfs::DirFd::Cwd(),
                            absl::StrCat(std::getenv("TEST_TMPDIR"), "/", name),
                            O_RDWR | O_CREAT | O_TRUNC, 0600));
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::backing::Pwrite(counted, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      ASSERT_THAT(dcfs::backing::Fsync(counted), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(auto stats,
                         dcfs::testonly::ReadFileToString(
                             absl::StrCat(kInstance, "/per_cpu/cpu0/stats")));
    if (size == "1") {
      EXPECT_THAT(CheckTraceStats(stats),
                  absl_testing::StatusIs(absl::StatusCode::kDataLoss));
    } else {
      EXPECT_THAT(CheckTraceStats(stats), IsOk());
    }
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "finish", device, absl::StrCat(st.st_ino)}),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        auto ledger, dcfs::testonly::ReadFileToString("/tmp/cost-file-writes"));
    EXPECT_NE(ledger.find("excluded_bytes=524288\n"), std::string::npos)
        << ledger;
  }
}

TEST(CostCollectionGuestTest, FullKernelMapFailsClosed) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  // One raw device key and one file key cannot fit in a one-entry sum map.
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino), "1", "1"}),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto fd, dcfs::backing::Openat(
                   dcfs::DirFd::Cwd(),
                   absl::StrCat(std::getenv("TEST_TMPDIR"), "/full-shm"),
                   O_WRONLY | O_CREAT | O_TRUNC, 0600));
  const std::string page(4096, 'x');
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::backing::Write(fd, page.data(), page.size()));
  ASSERT_EQ(n, page.size());
  ASSERT_THAT(dcfs::backing::Fsync(fd), IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
