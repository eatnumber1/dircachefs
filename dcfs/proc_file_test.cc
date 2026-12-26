// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_file.h"

#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <string>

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

namespace dcfs {
namespace {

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
                       BackingWrite(fd, contents.data(), contents.size()));
  ASSERT_EQ(written, contents.size());
  EXPECT_THAT(ReadProcFile(path), IsOkAndHolds(contents));
  // An open one too, from its start each time.
  ASSERT_OK_AND_ASSIGN(FileDescriptor open, syscalls::open(path, O_RDONLY));
  EXPECT_THAT(ReadProcFile(open), IsOkAndHolds(contents));
  EXPECT_THAT(ReadProcFile(open), IsOkAndHolds(contents));
}

}  // namespace
}  // namespace dcfs
