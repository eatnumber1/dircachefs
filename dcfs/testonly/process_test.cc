// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/process.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <thread>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/program_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

TEST(RunCommandTest, ASucceedingCommandIsOk) {
  EXPECT_THAT(RunCommand({"/bin/true"}), IsOk());
}

TEST(RunCommandTest, ANonZeroExitNamesTheCommandAndItsStatus) {
  EXPECT_THAT(RunCommand({"/bin/sh", "-c", "exit 3"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("`/bin/sh -c exit 3` exited with status 3")));
}

TEST(RunCommandTest, ASignalNamesTheCommandAndTheSignal) {
  EXPECT_THAT(RunCommand({"/bin/sh", "-c", "kill -9 $$"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("was killed by signal 9")));
}

TEST(RunCommandTest, AMissingProgramExitsWith127) {
  EXPECT_THAT(RunCommand({"/no/such/program"}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited with status 127")));
}

TEST(RunCommandTest, NoCommandIsAnError) {
  EXPECT_THAT(RunCommand({}), StatusIs(absl::StatusCode::kInternal,
                                       HasSubstr("RunCommand of no command")));
}

TEST(DescribeWaitStatusTest, SaysHowAChildEnded) {
  EXPECT_EQ(DescribeWaitStatus(7 << 8), "exited with status 7");
  EXPECT_EQ(DescribeWaitStatus(9), "was killed by signal 9");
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
  ASSERT_OK_AND_ASSIGN(FileDescriptor bound, BoundUnixDatagramSocket(path));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
  EXPECT_TRUE(S_ISSOCK(st.st_mode));
  EXPECT_EQ(StatusToErrno(BoundUnixDatagramSocket(path).status()), EADDRINUSE);
}

TEST(BoundUnixDatagramSocketTest, AnOverlongPathIsRefused) {
  EXPECT_THAT(BoundUnixDatagramSocket(std::string(200, 'x')),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(BoundUnixDatagramSocketTest, AnUnreachablePathKeepsItsErrno) {
  EXPECT_THAT(BoundUnixDatagramSocket("/no-such-dir/socket"),
              StatusIs(absl::StatusCode::kNotFound));
}

// How a test child that the helper ran in ended: each exit status but
// kAsRequired names what the child found wrong.
constexpr int kAsRequired = 0;
constexpr int kNoChroot = 1;
constexpr int kAnotherAnswer = 2;
// The helper's own child was left unreaped: this process still has a child.
constexpr int kChildLeft = 3;
constexpr uid_t kAnyOutside = 1000;

// How a child that runs `in_child`, then exits with what it returns unless a
// child of its own is left (kChildLeft), ended (DescribeWaitStatus). The test
// child has no other children, so a waitpid(2) of any is ECHILD only if the
// helper reaped its own.
absl::StatusOr<std::string> HowAChildEnded(absl::FunctionRef<int()> in_child) {
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    int code = in_child();
    int ignored = 0;
    absl::Status any = syscalls::waitpid(-1, &ignored, WNOHANG).status();
    syscalls::_exit(StatusToErrno(any) == ECHILD ? code : kChildLeft);
  }
  int wait_status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status());
  return DescribeWaitStatus(wait_status);
}

// The file of a program that runs is not opened for writing until it ends.
TEST(RunCopiedProgramTest, ItsFileIsBusyWhileItRuns) {
  std::string path = absl::StrCat(NewDirectory("program"), "/program");
  ASSERT_OK_AND_ASSIGN(pid_t program, RunCopiedProgram(path));
  EXPECT_EQ(StatusToErrno(syscalls::open(path, O_RDWR).status()), ETXTBSY);
  EXPECT_THAT(syscalls::open(path, O_RDONLY), IsOk());
  ASSERT_THAT(EndProgram(program), IsOk());
  EXPECT_THAT(WaitUntilWritable(path), IsOk());
}

// The wait lasts until the program ends, which it does only once the waiter
// sleeps, and the file is then open to writers.
TEST(WaitUntilWritableTest, ItWaitsForTheProgramToEnd) {
  std::string path = absl::StrCat(NewDirectory("waited"), "/program");
  ASSERT_OK_AND_ASSIGN(pid_t program, RunCopiedProgram(path));
  std::string waiter =
      absl::StrCat("/proc/self/task/", syscalls::gettid(), "/status");
  std::thread ender([&] {
    // Nothing signals that a thread sleeps, so it is asked.
    absl::StatusOr<std::string> status = "";
    while (status.ok() && !absl::StrContains(*status, "State:\tS")) {
      std::this_thread::yield();
      status = ReadFileToString(waiter);
    }
    EXPECT_THAT(status, IsOk());
    EXPECT_THAT(EndProgram(program), IsOk());
  });
  EXPECT_THAT(WaitUntilWritable(path), IsOk());
  EXPECT_THAT(syscalls::open(path, O_RDWR), IsOk());
  ender.join();
}

// Any refusal but the program's is the caller's to see.
TEST(WaitUntilWritableTest, AnotherFailureIsReturned) {
  std::string missing = absl::StrCat(NewDirectory("no_program"), "/missing");
  EXPECT_EQ(StatusToErrno(WaitUntilWritable(missing)), ENOENT);
}

// The namespace is made and its child reaped.
TEST(UserNamespaceMappingRootToTest, TheChildIsReapedWhenTheNamespaceIsMade) {
  EXPECT_THAT(HowAChildEnded([] {
                return UserNamespaceMappingRootTo(kAnyOutside).ok()
                           ? kAsRequired
                           : kAnotherAnswer;
              }),
              IsOkAndHolds(absl::StrCat("exited with status ", kAsRequired)));
}

// A process in a chroot may not make a user namespace (kernel/
// user_namespace.c:create_user_ns, Linux v6.18: EPERM), so the helper's child
// exits without unsharing one, the helper says so, and the child is reaped.
// The chroot is made in a child of the test.
TEST(UserNamespaceMappingRootToTest, AChildThatCannotUnshareIsAnError) {
  std::string jail = NewDirectory("jail");
  EXPECT_THAT(HowAChildEnded([&jail] {
                if (!syscalls::chroot(jail).ok()) return kNoChroot;
                absl::Status made =
                    UserNamespaceMappingRootTo(kAnyOutside).status();
                bool the_error =
                    absl::IsInternal(made) &&
                    absl::StrContains(absl::StrCat(made), "before it unshared");
                return the_error ? kAsRequired : kAnotherAnswer;
              }),
              IsOkAndHolds(absl::StrCat("exited with status ", kAsRequired)));
}

}  // namespace
}  // namespace dcfs
