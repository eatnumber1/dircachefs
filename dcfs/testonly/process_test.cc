// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/process.h"

#include <sys/stat.h>

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

TEST(RunCommandTest, ASucceedingCommandIsOk) {
  EXPECT_THAT(testonly::RunCommand({"/bin/true"}), IsOk());
}

TEST(RunCommandTest, ANonZeroExitNamesTheCommandAndItsStatus) {
  EXPECT_THAT(testonly::RunCommand({"/bin/sh", "-c", "exit 3"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("`/bin/sh -c exit 3` exited with status 3")));
}

TEST(RunCommandTest, ASignalNamesTheCommandAndTheSignal) {
  EXPECT_THAT(testonly::RunCommand({"/bin/sh", "-c", "kill -9 $$"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("was killed by signal 9")));
}

TEST(RunCommandTest, AMissingProgramExitsWith127) {
  EXPECT_THAT(testonly::RunCommand({"/no/such/program"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited with status 127")));
}

TEST(RunCommandTest, NoCommandIsAnError) {
  EXPECT_THAT(testonly::RunCommand({}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("RunCommand of no command")));
}

TEST(DescribeWaitStatusTest, SaysHowAChildEnded) {
  EXPECT_EQ(testonly::DescribeWaitStatus(7 << 8), "exited with status 7");
  EXPECT_EQ(testonly::DescribeWaitStatus(9), "was killed by signal 9");
}

// A directory of its own on the guest's disk (TEST_TMPDIR).
std::string NewDirectory(std::string_view name) {
  std::string dir =
      absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"), "/", name);
  EXPECT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  return dir;
}

// The notification socket of a daemon that sd_notify(3)s: a datagram socket
// bound to a path, which then names a socket.
TEST(BoundUnixDatagramSocketTest, LeavesASocketAtItsPath) {
  std::string path = absl::StrCat(NewDirectory("notify"), "/socket");
  ASSERT_OK_AND_ASSIGN(FileDescriptor bound,
                       testonly::BoundUnixDatagramSocket(path));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
  EXPECT_TRUE(S_ISSOCK(st.st_mode));
  EXPECT_EQ(StatusToErrno(testonly::BoundUnixDatagramSocket(path).status()),
            EADDRINUSE);
}

TEST(BoundUnixDatagramSocketTest, AnOverlongPathIsRefused) {
  EXPECT_THAT(testonly::BoundUnixDatagramSocket(std::string(200, 'x')),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(BoundUnixDatagramSocketTest, AnUnreachablePathKeepsItsErrno) {
  EXPECT_THAT(testonly::BoundUnixDatagramSocket("/no-such-dir/socket"),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
