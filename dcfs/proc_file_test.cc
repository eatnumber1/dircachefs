// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/proc_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_door.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

TEST(ProcFileTest, AFileThatCannotBeOpenedIsItsOpensError) {
  absl::StatusOr<std::string> read = ReadProcFile("/proc/self/no-such-file");
  EXPECT_EQ(StatusToErrno(read.status()), ENOENT) << read.status();
}

// A file longer than the read buffer (64 KiB) comes back whole, in order.
// Nothing in procfs is that long and fixed, so a file of the test's own
// stands in: ReadProcFile reads any file to its end.
TEST(ProcFileTest, AFileLongerThanTheBufferIsReadWhole) {
  std::string contents;
  for (int i = 0; contents.size() < 200000; ++i) {
    absl::StrAppend(&contents, i, "\n");
  }
  std::string path = absl::StrCat(::testing::TempDir(), "long");
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(path, O_WRONLY | O_CREAT, 0600));
  ASSERT_OK_AND_ASSIGN(size_t written,
                       backing::Write(fd, contents.data(), contents.size()));
  ASSERT_EQ(written, contents.size());
  EXPECT_THAT(ReadProcFile(path), IsOkAndHolds(contents));
}

// procfs is no backing filesystem: a daemon whose backing door is poisoned
// (dcfs/backing_door.h) still reads it, its mount table and the start time
// of its owner link included. In a child: the door stays poisoned.
TEST(ProcFileTest, APoisonedBackingDoorDoesNotStopIt) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    PoisonBacking();
    bool read =
        ReadMountinfo().ok() && ProcessStartTime(syscalls::getpid()).ok();
    syscalls::_exit(read ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_EQ(wait_status, 0);
}

// proc(5)'s /proc/<pid>/stat: the start time is the 22nd field, and the
// command (the 2nd) is in parentheses and may hold spaces and parentheses.
TEST(StartTimeOfStatTest, TheStartTimeIsTheTwentySecondField) {
  EXPECT_EQ(StartTimeOfStat("42 (dcfs) S 1 42 42 0 -1 4194560 100 0 0 0 1 2 0 "
                            "0 20 0 1 0 98765 1000 10"),
            std::optional<uint64_t>(98765));
  EXPECT_EQ(StartTimeOfStat("42 (a) b) (c) S 1 42 42 0 -1 4194560 100 0 0 0 1 "
                            "2 0 0 20 0 1 0 555 1000 10"),
            std::optional<uint64_t>(555));
  EXPECT_EQ(StartTimeOfStat("42 (dcfs) S 1 2 3"), std::nullopt);
  EXPECT_EQ(StartTimeOfStat("no parentheses"), std::nullopt);
}

// This process's start time does not change; a pid that names no process
// is ENOENT.
TEST(ProcessStartTimeTest, OfThisProcessAndOfNone) {
  ASSERT_OK_AND_ASSIGN(uint64_t first, ProcessStartTime(syscalls::getpid()));
  EXPECT_THAT(ProcessStartTime(syscalls::getpid()), IsOkAndHolds(first));
  EXPECT_EQ(StatusToErrno(ProcessStartTime(-1).status()), ENOENT);
}

}  // namespace
}  // namespace dcfs
