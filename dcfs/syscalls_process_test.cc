// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/syscalls_process.h"

#include <bits/types/struct_sched_param.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
// include-cleaner looks for the W* macros in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Field;

// The shell's exit status for a command that cannot be run (sh(1), "Exit
// Status"), which a child that failed to exec uses too.
constexpr int kExecFailed = 127;

TEST(SyscallsProcessTest, ForkWaitpidReportsTheChildsExitStatus) {
  // Any exit status the child would not get by chance.
  constexpr int kChildsExit = 7;
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) syscalls::_exit(kChildsExit);
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0),
              ::absl_testing::IsOkAndHolds(*pid));
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kChildsExit);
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
    while (true) LogIfFailed(syscalls::pause(), "the child waits again");
  }
  ASSERT_THAT(syscalls::kill(*pid, SIGKILL), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGKILL);
}

// pause(2): "only returns when a signal was caught and the signal-catching
// function returned", with EINTR. The child sends the signal until it is
// killed, so one comes after the call has begun, whichever is first; if this
// process ends before it kills the child, the child ends too.
TEST(SyscallsProcessTest, PauseReturnsEintrAfterACaughtSignal) {
  ASSERT_THAT(syscalls::sigaction(SIGUSR1, [](int) {}), IsOk());
  pid_t self = syscalls::getpid();
  ASSERT_OK_AND_ASSIGN(pid_t sender, syscalls::fork());
  if (sender == 0) {
    while (syscalls::getppid() == self) {
      LogIfFailed(syscalls::kill(self, SIGUSR1), "the signal is not sent");
    }
    syscalls::_exit(0);
  }
  absl::Status paused = syscalls::pause();
  // The rest waits, and is not to be interrupted.
  ASSERT_THAT(syscalls::sigaction(SIGUSR1, SIG_IGN), IsOk());
  ASSERT_THAT(syscalls::kill(sender, SIGKILL), IsOk());
  EXPECT_THAT(syscalls::waitpid(sender, nullptr, 0), IsOkAndHolds(sender));
  EXPECT_THAT(syscalls::sigaction(SIGUSR1, SIG_DFL), IsOk());
  EXPECT_EQ(StatusToErrno(paused), EINTR);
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
    LogIfFailed(syscalls::execv("/bin/sh", argv), "the program is not run");
    syscalls::_exit(kExecFailed);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 5);
}

TEST(SyscallsProcessTest, ExecveOfAMissingProgramIsEnoent) {
  std::vector<std::string> argv = {"no_such_program"};
  std::vector<std::string> envp = {"A=b"};
  absl::Status status = syscalls::execve("/no/such/program", argv, envp);
  ASSERT_FALSE(status.ok());
  EXPECT_EQ(StatusToErrno(status), ENOENT);
}

// The exit status of `sh -c script` run by execve with exactly `envp` as its
// environment.
int ExecveShellExitStatus(const std::string &script,
                          const std::vector<std::string> &envp) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  EXPECT_THAT(pid, IsOk());
  std::vector<std::string> argv = {"sh", "-c", script};
  if (*pid == 0) {
    LogIfFailed(syscalls::execve("/bin/sh", argv, envp),
                "the program is not run");
    syscalls::_exit(kExecFailed);
  }
  int status = 0;
  EXPECT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(status));
  return WEXITSTATUS(status);
}

TEST(SyscallsProcessTest, ExecveGivesTheProgramExactlyTheEnvironment) {
  std::string script = "test \"$DCFS_EXECVE_VARIABLE\" = given";
  EXPECT_EQ(ExecveShellExitStatus(script, {"DCFS_EXECVE_VARIABLE=given"}), 0);
  EXPECT_EQ(ExecveShellExitStatus(script, {"OTHER=given"}), 1);
}

// Spawns `/bin/sh -c script` with `actions` and `envp` and returns its exit
// status.
int SpawnShellExitStatus(const std::string &script,
                         const std::vector<syscalls::SpawnAction> &actions,
                         const std::vector<std::string> &envp = {}) {
  std::vector<std::string> argv = {"sh", "-c", script};
  absl::StatusOr<pid_t> pid =
      syscalls::posix_spawn("/bin/sh", actions, argv, envp);
  if (!pid.ok()) {
    ADD_FAILURE() << pid.status();
    return -1;
  }
  int status = 0;
  EXPECT_THAT(syscalls::waitpid(*pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFEXITED(status));
  return WEXITSTATUS(status);
}

// The errno posix_spawn of /bin/sh with `actions` fails with; 0 if it spawned.
int SpawnFailureErrno(const std::vector<syscalls::SpawnAction> &actions) {
  std::vector<std::string> argv = {"sh"};
  absl::StatusOr<pid_t> pid =
      syscalls::posix_spawn("/bin/sh", actions, argv, {});
  if (pid.ok()) {
    ADD_FAILURE() << "spawned, pid " << *pid;
    return 0;
  }
  return StatusToErrno(pid.status());
}

TEST(SyscallsProcessTest, PosixSpawnOfAMissingProgramIsEnoent) {
  std::vector<std::string> argv = {"no_such_program"};
  absl::StatusOr<pid_t> pid =
      syscalls::posix_spawn("/no/such/program", {}, argv, {});
  ASSERT_FALSE(pid.ok());
  EXPECT_EQ(StatusToErrno(pid.status()), ENOENT);
}

TEST(SyscallsProcessTest, PosixSpawnRunsTheProgramWithItsEnvironment) {
  std::string script = "test \"$DCFS_SPAWN_VARIABLE\" = given; exit $?";
  EXPECT_EQ(SpawnShellExitStatus(script, {}, {"DCFS_SPAWN_VARIABLE=given"}), 0);
  EXPECT_EQ(SpawnShellExitStatus(script, {}, {"OTHER=given"}), 1);
}

TEST(SyscallsProcessTest, PosixSpawnChdirStartsTheChildInTheDirectory) {
  EXPECT_EQ(SpawnShellExitStatus("test \"$(pwd)\" = /",
                                 {syscalls::SpawnAction::Chdir("/")}),
            0);
  EXPECT_EQ(SpawnFailureErrno({syscalls::SpawnAction::Chdir("/no/such/dir")}),
            ENOENT);
}

TEST(SyscallsProcessTest, PosixSpawnOpenMakesTheFileTheChildsDescriptor) {
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       MakeTempDirectory("/tmp", "spawn_open_"));
  std::string input = absl::StrCat(directory, "/input");
  std::string output = absl::StrCat(directory, "/output");
  ASSERT_THAT(WriteStringToFile(input, "hello\n"), IsOk());
  // chosen: rw-------, a file only the test reads back.
  constexpr mode_t kOutputMode = 0600;
  EXPECT_EQ(SpawnShellExitStatus(
                "read word; echo \"got $word\"",
                {syscalls::SpawnAction::Open(STDIN_FILENO, input, O_RDONLY, 0),
                 syscalls::SpawnAction::Open(STDOUT_FILENO, output,
                                             O_WRONLY | O_CREAT | O_TRUNC,
                                             kOutputMode)}),
            0);
  EXPECT_THAT(ReadFileToString(output), IsOkAndHolds("got hello\n"));
  EXPECT_EQ(SpawnFailureErrno({syscalls::SpawnAction::Open(
                STDIN_FILENO, directory + "/missing", O_RDONLY, 0)}),
            ENOENT);
  RemoveAll(directory);
}

TEST(SyscallsProcessTest, PosixSpawnDup2CopiesTheCallersDescriptor) {
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       MakeTempDirectory("/tmp", "spawn_dup2_"));
  std::string output = absl::StrCat(directory, "/output");
  // chosen: rw-------, a file only the test reads back.
  constexpr mode_t kOutputMode = 0600;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, output, O_WRONLY | O_CREAT | O_TRUNC,
                    kOutputMode));
  EXPECT_EQ(SpawnShellExitStatus("echo copied",
                                 {syscalls::SpawnAction::Dup2(
                                     DescriptorNumber(file), STDOUT_FILENO)}),
            0);
  EXPECT_THAT(ReadFileToString(output), IsOkAndHolds("copied\n"));
  RemoveAll(directory);
}

TEST(SyscallsProcessTest, PosixSpawnRunsTheActionsInTheOrderGiven) {
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       MakeTempDirectory("/tmp", "spawn_order_"));
  ASSERT_THAT(WriteStringToFile(directory + "/relative", "ordered\n"), IsOk());
  std::string script = "read word; test \"$word\" = ordered";
  // A relative path opens in the directory the earlier Chdir made current.
  EXPECT_EQ(SpawnShellExitStatus(
                script, {syscalls::SpawnAction::Chdir(directory),
                         syscalls::SpawnAction::Open(STDIN_FILENO, "relative",
                                                     O_RDONLY, 0)}),
            0);
  // In the other order it opens in the caller's directory, which has none.
  EXPECT_EQ(SpawnFailureErrno({syscalls::SpawnAction::Open(
                                   STDIN_FILENO, "relative", O_RDONLY, 0),
                               syscalls::SpawnAction::Chdir(directory)}),
            ENOENT);
  RemoveAll(directory);
}

TEST(SyscallsProcessTest, PosixSpawnDup2OfAnInvalidDescriptorIsEbadf) {
  EXPECT_EQ(SpawnFailureErrno({syscalls::SpawnAction::Dup2(-1, STDOUT_FILENO)}),
            EBADF);
}

TEST(SyscallsProcessTest, Dup2ReplacesTheTargetDescriptor) {
  absl::StatusOr<FileDescriptor> a =
      BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  absl::StatusOr<FileDescriptor> b =
      BackingOpenat(DirFd::kCwd, "/dev/zero", O_RDONLY);
  ASSERT_THAT(a, IsOk());
  ASSERT_THAT(b, IsOk());
  ASSERT_THAT(syscalls::dup2(*a, DescriptorNumber(*b)), IsOk());
  char c = 'x';
  // The target now reads like /dev/null: end of file at once.
  EXPECT_THAT(BackingRead(*b, &c, 1), ::absl_testing::IsOkAndHolds(0u));
  EXPECT_FALSE(syscalls::dup2(FileDescriptor(), DescriptorNumber(*b)).ok());
}

// Onto a descriptor held: the holder's number now reads like the source, and
// an empty target (no number) is EBADF.
TEST(SyscallsProcessTest, Dup2OntoAHeldDescriptorReplacesWhatItRefersTo) {
  absl::StatusOr<FileDescriptor> a =
      BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  absl::StatusOr<FileDescriptor> b =
      BackingOpenat(DirFd::kCwd, "/dev/zero", O_RDONLY);
  ASSERT_THAT(a, IsOk());
  ASSERT_THAT(b, IsOk());
  ASSERT_THAT(syscalls::dup2(*a, *b), IsOk());
  char c = 'x';
  EXPECT_THAT(BackingRead(*b, &c, 1), ::absl_testing::IsOkAndHolds(0u));
  EXPECT_EQ(StatusToErrno(syscalls::dup2(*a, FileDescriptor())), EBADF);
}

// A child stopped on SIGSTOP has not exited: WNOHANG reports nothing (si_pid
// 0). Once it is killed, WNOWAIT reports the exit and leaves it to waitpid.
TEST(SyscallsProcessTest, WaitidReportsAnExitWithoutReapingIt) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  ASSERT_THAT(pid, IsOk());
  if (*pid == 0) {
    LogIfFailed(syscalls::kill(syscalls::getpid(), SIGSTOP),
                "the child is not stopped");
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
    LogIfFailed(syscalls::pause(), "the child ends after its pause");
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
  // CPU 0 alone: the lowest bit of a set's first word (sched_setaffinity(2)'s
  // bit mask, an array of unsigned long).
  constexpr size_t kWords = sizeof(cpu_set_t) / sizeof(uint64_t);
  auto mask =
      std::bit_cast<cpu_set_t>(std::array<uint64_t, kWords>{uint64_t{1}});
  EXPECT_THAT(syscalls::sched_setaffinity(0, mask), IsOk());
}

TEST(SyscallsProcessTest, SchedGetaffinityIsWhatWasSet) {
  constexpr size_t kWords = sizeof(cpu_set_t) / sizeof(uint64_t);
  using Words = std::array<uint64_t, kWords>;
  constexpr Words kFirstCpu = {1};
  ASSERT_THAT(
      syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(kFirstCpu)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(cpu_set_t mask, syscalls::sched_getaffinity(0));
  EXPECT_EQ(std::bit_cast<Words>(mask), kFirstCpu);
}

TEST(SyscallsProcessTest, SchedGetaffinityOfNoProcessIsEsrch) {
  // chosen: above the largest pid_max, so no process has it (proc(5)).
  constexpr pid_t kNoProcess = 1 << 30;
  EXPECT_EQ(StatusToErrno(syscalls::sched_getaffinity(kNoProcess).status()),
            ESRCH);
}

TEST(SyscallsProcessTest, SchedSetaffinityWithAnEmptyMaskIsEinval) {
  cpu_set_t mask = {};
  absl::Status rc = syscalls::sched_setaffinity(0, mask);
  EXPECT_EQ(StatusToErrno(rc), EINVAL);
}

TEST(SyscallsProcessTest, SchedSetschedulerOfAnUnknownPolicyIsEinval) {
  // chosen: no scheduling policy has this number (sched(7)).
  constexpr int kNoPolicy = 999;
  absl::Status rc = syscalls::sched_setscheduler(0, kNoPolicy, 0);
  EXPECT_EQ(StatusToErrno(rc), EINVAL);
  EXPECT_THAT(rc, StatusIs(::testing::_,
                           ::testing::HasSubstr("sched_setscheduler(0)")));
}

TEST(SyscallsProcessTest, SchedSetschedulerOfSelfToItsPolicyIsOk) {
  int policy = ::sched_getscheduler(0);
  ASSERT_NE(policy, -1);
  struct sched_param param = {};
  ASSERT_EQ(::sched_getparam(0, &param), 0);
  EXPECT_THAT(syscalls::sched_setscheduler(0, policy, param.sched_priority),
              IsOk());
}

// A test stands in for the peer a daemon notifies through $NOTIFY_SOCKET
// (sd_notify(3)) with a bound datagram socket. socket(2) and bind(2) must keep
// their errno, as the other wrappers do.
TEST(SyscallsProcessTest, SocketAndBindKeepOwnershipAndErrors) {
  absl::StatusOr<FileDescriptor> socket =
      syscalls::socket(AF_UNIX, SOCK_DGRAM, 0);
  ASSERT_THAT(socket, IsOk());
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(*socket), IsOkAndHolds(FD_CLOEXEC));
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
  absl::c_copy(name, std::span(address.sun_path).subspan(1).begin());
  auto length =
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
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

// What was sent before the reader's shutdown is still read, then the end; a
// later send fails.
TEST(SyscallsProcessTest, ShutdownOfTheReaderKeepsWhatWasSent) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[reader, sender] = pair;
  std::string_view sent = "before";
  ASSERT_THAT(syscalls::send(sender, sent.data(), sent.size(), MSG_NOSIGNAL),
              IsOkAndHolds(sent.size()));
  ASSERT_THAT(syscalls::shutdown(reader, SHUT_RD), IsOk());
  EXPECT_EQ(StatusToErrno(
                syscalls::send(sender, sent.data(), 1, MSG_NOSIGNAL).status()),
            EPIPE);
  std::string got(sent.size() + 1, ' ');
  EXPECT_THAT(BackingRead(reader, got.data(), got.size()),
              IsOkAndHolds(sent.size()));
  EXPECT_THAT(got, testing::StartsWith(sent));
  EXPECT_THAT(BackingRead(reader, got.data(), got.size()), IsOkAndHolds(0u));
  // SHUT_RDWR is the last of them (sys/socket.h).
  EXPECT_EQ(StatusToErrno(syscalls::shutdown(reader, SHUT_RDWR + 1)), EINVAL);
}

}  // namespace
}  // namespace dcfs
