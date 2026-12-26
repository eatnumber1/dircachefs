// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each call of the daemon on a backing file that dcfs/testonly/io_counts.h says
// it counts is counted, linked with the daemon's own list of `--wrap` names
// (IO_COUNTS_WRAPS). The linker takes a name that no code calls without a word:
// under _FILE_OFFSET_BITS=64 ftruncate is ftruncate64, and a wrapped ftruncate
// counted nothing.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/io_counts.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

struct Call {
  std::string name;
  absl::AnyInvocable<absl::Status()> make;
  // What the call adds to the backing's counts.
  IoClassCounts adds;
};

// The counts as text, which a failure shows.
std::string Text(const IoClassCounts &c) {
  return absl::StrCat("read ", c.read_calls, " of ", c.read_bytes, ", write ",
                      c.write_calls, " of ", c.write_bytes, ", sync ",
                      c.sync_calls, ", resize ", c.resize_calls);
}

IoClassCounts Less(const IoClassCounts &a, const IoClassCounts &b) {
  return {.read_calls = a.read_calls - b.read_calls,
          .read_bytes = a.read_bytes - b.read_bytes,
          .write_calls = a.write_calls - b.write_calls,
          .write_bytes = a.write_bytes - b.write_bytes,
          .sync_calls = a.sync_calls - b.sync_calls,
          .resize_calls = a.resize_calls - b.resize_calls};
}

TEST(IoCountsWrapsTest, EveryCallOnABackingFileIsCounted) {
  constexpr mode_t kMode = 0600;
  constexpr off_t kLength = 4096;
  std::string path = absl::StrCat(::testing::TempDir(), "/counted");
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC, kMode));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy,
                       syscalls::open(absl::StrCat(path, ".copy"),
                                      O_RDWR | O_CREAT | O_TRUNC, kMode));
  constexpr size_t kBytes = 4;
  std::array<char, kBytes> bytes = {'d', 'a', 't', 'a'};
  struct iovec iov = {.iov_base = bytes.data(), .iov_len = bytes.size()};
  Call calls[] = {
      {.name = "pwrite",
       .make =
           [&] {
             return BackingPwrite(file, bytes.data(), bytes.size(), 0).status();
           },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "pwritev",
       .make = [&] { return BackingPwritev(file, &iov, 1, 0).status(); },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "pwritev2",
       .make =
           [&] {
             return BackingPwritev2(file, std::span(&iov, 1), 0, 0).status();
           },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "pread",
       .make =
           [&] {
             return BackingPread(file, bytes.data(), bytes.size(), 0).status();
           },
       .adds = {.read_calls = 1, .read_bytes = kBytes}},
      {.name = "preadv",
       .make = [&] { return BackingPreadv(file, &iov, 1, 0).status(); },
       .adds = {.read_calls = 1, .read_bytes = kBytes}},
      {.name = "copy_file_range",
       .make =
           [&] {
             return BackingCopyFileRange(file, 0, copy, 0, bytes.size(), 0)
                 .status();
           },
       .adds = {.read_calls = 1,
                .read_bytes = kBytes,
                .write_calls = 1,
                .write_bytes = kBytes}},
      {.name = "fsync",
       .make = [&] { return BackingFsync(file); },
       .adds = {.sync_calls = 1}},
      {.name = "fdatasync",
       .make = [&] { return BackingFdatasync(file); },
       .adds = {.sync_calls = 1}},
      {.name = "syncfs",
       .make = [&] { return BackingSyncfs(file); },
       .adds = {.sync_calls = 1}},
      {.name = "ftruncate",
       .make = [&] { return BackingFtruncate(file, kLength); },
       .adds = {.resize_calls = 1}},
      {.name = "truncate",
       .make = [&] { return BackingTruncate(path, kLength / 2); },
       .adds = {.resize_calls = 1}},
      {.name = "fallocate",
       .make = [&] { return BackingFallocate(file, 0, 0, kLength); },
       .adds = {.resize_calls = 1}},
  };
  for (Call &call : calls) {
    SCOPED_TRACE(call.name);
    IoClassCounts before = IoCountsNow().backing;
    ASSERT_THAT(call.make(), IsOk());
    EXPECT_EQ(Text(Less(IoCountsNow().backing, before)), Text(call.adds));
  }
}

}  // namespace
}  // namespace dcfs
