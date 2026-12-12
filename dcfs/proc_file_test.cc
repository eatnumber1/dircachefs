// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/proc_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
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
// (dcfs/backing_door.h) still reads it, its mount table included. In a
// child: the door stays poisoned.
TEST(ProcFileTest, APoisonedBackingDoorDoesNotStopIt) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    PoisonBacking();
    syscalls::_exit(ReadMountinfo().ok() ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_EQ(wait_status, 0);
}

}  // namespace
}  // namespace dcfs
