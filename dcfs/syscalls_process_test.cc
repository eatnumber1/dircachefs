// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syscalls_process.h"

#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Field;

TEST(SyscallsProcessTest, ForkWaitpidReportsTheChildsExitStatus) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) syscalls::_exit(7);
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0),
              ::absl_testing::IsOkAndHolds(*pid));
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 7);
}

// With no set_tid, clone3 is fork: a child that exits and is reaped.
TEST(SyscallsProcessTest, Clone3WithoutPidsMakesAChild) {
  // Any exit status the child would not get by chance.
  constexpr int kChildsExit = 7;
  absl::StatusOr<pid_t> pid = syscalls::clone3({});
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) syscalls::_exit(kChildsExit);
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOkAndHolds(*pid));
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kChildsExit);
}

// More pids than pid namespace levels can exist is EINVAL: MAX_PID_NS_LEVEL
// is 32 (include/linux/pid_namespace.h; kernel/fork.c:copy_clone_args_from_user
// (Linux v7.3-rc7)).
TEST(SyscallsProcessTest, Clone3WithMorePidsThanLevelsIsEinval) {
  constexpr size_t kMorePidsThanLevels = 33;
  std::vector<pid_t> pids(kMorePidsThanLevels, 1);
  EXPECT_EQ(StatusToErrno(syscalls::clone3(pids).status()), EINVAL);
}

// A pid that is taken is EEXIST (kernel/pid.c:alloc_pid (Linux v7.3-rc7)):
// pid 1, the guest's init, in the test's own pid namespace.
TEST(SyscallsProcessTest, Clone3AtATakenPidIsEexist) {
  std::vector<pid_t> pids = {1};
  EXPECT_EQ(StatusToErrno(syscalls::clone3(pids).status()), EEXIST);
}

TEST(SyscallsProcessTest, KillStopsAChildAndWaitpidSeesTheSignal) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) {
    while (true) syscalls::pause().IgnoreError();
  }
  ASSERT_THAT(syscalls::kill(*pid, SIGKILL), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGKILL);
}

TEST(SyscallsProcessTest, ExecvOfAMissingProgramIsEnoent) {
  const std::vector<std::string> argv = {"no_such_program"};
  absl::Status status = syscalls::execv("/no/such/program", argv);
  ASSERT_FALSE(status.ok());
  EXPECT_EQ(StatusToErrno(status), ENOENT);
}

TEST(SyscallsProcessTest, ExecvRunsTheProgramWithTheGivenArguments) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  const std::vector<std::string> argv = {"sh", "-c", "exit 5"};
  if (*pid == 0) {
    syscalls::execv("/bin/sh", argv).IgnoreError();
    syscalls::_exit(127);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 5);
}

TEST(SyscallsProcessTest, Dup2ReplacesTheTargetDescriptor) {
  absl::StatusOr<FileDescriptor> a =
      backing::Openat(DirFd::Cwd(), "/dev/null", O_RDONLY);
  absl::StatusOr<FileDescriptor> b =
      backing::Openat(DirFd::Cwd(), "/dev/zero", O_RDONLY);
  ASSERT_THAT(a, IsOk());
  ASSERT_THAT(b, IsOk());
  ASSERT_THAT(syscalls::dup2(*a, testonly::DescriptorNumber(*b)), IsOk());
  char c = 'x';
  // The target now reads like /dev/null: end of file at once.
  EXPECT_THAT(backing::Read(*b, &c, 1), ::absl_testing::IsOkAndHolds(0u));
  EXPECT_FALSE(
      syscalls::dup2(FileDescriptor(), testonly::DescriptorNumber(*b)).ok());
}

// A child stopped on SIGSTOP has not exited: WNOHANG reports nothing (si_pid
// 0). Once it is killed, WNOWAIT reports the exit and leaves it to waitpid.
TEST(SyscallsProcessTest, WaitidReportsAnExitWithoutReapingIt) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) {
    syscalls::kill(syscalls::getpid(), SIGSTOP).IgnoreError();
    syscalls::_exit(0);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, WUNTRACED), IsOk());
  EXPECT_THAT(syscalls::waitid(*pid, WEXITED | WNOHANG | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, 0)));
  ASSERT_THAT(syscalls::kill(*pid, SIGKILL), IsOk());
  EXPECT_THAT(syscalls::waitid(*pid, WEXITED | WNOWAIT),
              IsOkAndHolds(Field(&syscalls::WaitIdResult::pid, *pid)));
  EXPECT_THAT(syscalls::waitpid(*pid, &status, 0), IsOkAndHolds(*pid));
  EXPECT_EQ(StatusToErrno(syscalls::waitid(*pid, WEXITED).status()), ECHILD);
}

// waitid(2): "si_code ... CLD_EXITED, CLD_KILLED or CLD_DUMPED" and "si_status
// ... the exit status of the child, or the signal that caused the child to
// terminate, stop or continue".
TEST(SyscallsProcessTest, WaitidReportsHowTheChildEnded) {
  // chosen: any status but 0, so that a status left at 0 is noticed.
  constexpr int kExitStatus = 7;
  absl::StatusOr<pid_t> exits = syscalls::fork();
  ASSERT_THAT(exits, IsOk());
  if (*exits == 0) syscalls::_exit(kExitStatus);
  EXPECT_THAT(
      syscalls::waitid(*exits, WEXITED),
      IsOkAndHolds(AllOf(Field(&syscalls::WaitIdResult::pid, *exits),
                         Field(&syscalls::WaitIdResult::code, CLD_EXITED),
                         Field(&syscalls::WaitIdResult::status, kExitStatus))));

  absl::StatusOr<pid_t> killed = syscalls::fork();
  ASSERT_THAT(killed, IsOk());
  if (*killed == 0) {
    syscalls::pause().IgnoreError();
    syscalls::_exit(0);
  }
  ASSERT_THAT(syscalls::kill(*killed, SIGKILL), IsOk());
  EXPECT_THAT(
      syscalls::waitid(*killed, WEXITED),
      IsOkAndHolds(AllOf(Field(&syscalls::WaitIdResult::code, CLD_KILLED),
                         Field(&syscalls::WaitIdResult::status, SIGKILL))));
}

TEST(SyscallsProcessTest, WaitpidOfNoChildIsEchild) {
  int status = 0;
  auto rc = syscalls::waitpid(-1, &status, WNOHANG);
  ASSERT_FALSE(rc.ok());
  EXPECT_EQ(StatusToErrno(rc.status()), ECHILD);
}

TEST(SyscallsProcessTest, SchedSetaffinityOfSelfIsOk) {
  cpu_set_t mask;
  CPU_ZERO(&mask);
  CPU_SET(0, &mask);
  EXPECT_THAT(syscalls::sched_setaffinity(0, mask), IsOk());
}

TEST(SyscallsProcessTest, SchedSetaffinityWithAnEmptyMaskIsEinval) {
  cpu_set_t mask;
  CPU_ZERO(&mask);
  absl::Status rc = syscalls::sched_setaffinity(0, mask);
  EXPECT_EQ(StatusToErrno(rc), EINVAL);
}

// A test stands in for the peer a daemon notifies through $NOTIFY_SOCKET
// (sd_notify(3)) with a bound datagram socket. socket(2) and bind(2) must keep
// their errno, as the other wrappers do.
TEST(SyscallsProcessTest, SocketAndBindKeepOwnershipAndErrors) {
  absl::StatusOr<FileDescriptor> socket =
      syscalls::socket(AF_UNIX, SOCK_DGRAM, 0);
  ASSERT_THAT(socket, IsOk());
  EXPECT_THAT(syscalls::fcntl(*socket, F_GETFD), IsOkAndHolds(FD_CLOEXEC));
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  // unix(7): an empty sun_path requests an unused abstract address on Linux.
  const sockaddr &generic = reinterpret_cast<const sockaddr &>(address);
  EXPECT_THAT(syscalls::bind(*socket, generic, sizeof(address.sun_family)),
              IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::bind(*socket, generic, 0)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::socket(-1, SOCK_DGRAM, 0).status()),
            EAFNOSUPPORT);
}

// connect(2) reaches a bound datagram socket, and keeps its errno for one that
// is not there.
TEST(SyscallsProcessTest, ConnectReachesABoundSocketAndKeepsErrors) {
  // An abstract address (unix(7): sun_path starts with a NUL), of this
  // process alone.
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  std::string name = absl::StrCat("dcfs-connect-test-", syscalls::getpid());
  name.copy(address.sun_path + 1, name.size());
  socklen_t length = offsetof(sockaddr_un, sun_path) + 1 + name.size();
  const sockaddr &generic = reinterpret_cast<const sockaddr &>(address);
  ASSERT_OK_AND_ASSIGN(FileDescriptor sender,
                       syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  EXPECT_EQ(StatusToErrno(syscalls::connect(sender, generic, length)),
            ECONNREFUSED);
  ASSERT_OK_AND_ASSIGN(FileDescriptor bound,
                       syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  ASSERT_THAT(syscalls::bind(bound, generic, length), IsOk());
  EXPECT_THAT(syscalls::connect(sender, generic, length), IsOk());
}

}  // namespace
}  // namespace dcfs
