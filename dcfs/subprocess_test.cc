// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the helper that runs a program and reads its output, over the
// programs the guest has (busybox's).
#include "dcfs/subprocess.h"

#include <bits/types/sigset_t.h>
#include <fcntl.h>
// sigemptyset and the SIG* names are declared here, not in <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

extern "C" {
ssize_t __real_read(int fd, void *buf, size_t count);
ssize_t __real_send(int fd, const void *buf, size_t count, int flags);
int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);
int __real_socketpair(int domain, int type, int protocol, int fds[2]);
// pid_t is an int: this names no pid_t, whose header the style checks would
// then ask for.
int __real_fork();
int __real_dup2(int oldfd, int newfd);
}

namespace {

// The error the next read answers with (0: the real call). The parent's read
// of a child's output fails the way a socket can (EIO).
int g_read_error = 0;

// The error the next call of each of these answers with (0: the real call).
int g_send_error = 0;
int g_poll_error = 0;
int g_fork_error = 0;
// The call of socketpair that fails: 1 is the next one (0: none does).
int g_socketpair_countdown = 0;
// dup2 is called by the child only: the parent's copy of the error stays set
// until the test clears it.
int g_dup2_error = 0;

}  // namespace

extern "C" {
ssize_t __wrap_read(int fd, void *buf, size_t count) {
  if (g_read_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "read"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = std::exchange(g_read_error, 0);
    return -1;
  }
  return __real_read(fd, buf, count);
}
ssize_t __wrap_send(int fd, const void *buf, size_t count, int flags) {
  if (g_send_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "send"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = std::exchange(g_send_error, 0);
    return -1;
  }
  return __real_send(fd, buf, count, flags);
}
int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout) {
  if (g_poll_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "poll"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = std::exchange(g_poll_error, 0);
    return -1;
  }
  return __real_poll(fds, nfds, timeout);
}
int __wrap_socketpair(int domain, int type, int protocol, int fds[2]) {
  bool failing = false;
  if (g_socketpair_countdown > 0) {
    --g_socketpair_countdown;
    failing = g_socketpair_countdown == 0;
  }
  if (failing) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "socketpair"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = EMFILE;
    return -1;
  }
  return __real_socketpair(domain, type, protocol, fds);
}
int __wrap_fork() {
  if (g_fork_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fork"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = std::exchange(g_fork_error, 0);
    return -1;
  }
  return __real_fork();
}
int __wrap_dup2(int oldfd, int newfd) {
  if (g_dup2_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "dup2"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = g_dup2_error;
    return -1;
  }
  return __real_dup2(oldfd, newfd);
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

absl::StatusOr<ProgramRun> RunSh(
    const std::string &script, Capture capture,
    const FileDescriptor *forwarded_signals = nullptr) {
  const std::vector<std::string> argv = {"sh", "-c", script};
  return RunProgram("/bin/sh", argv, capture,
                    {.forwarded_signals = forwarded_signals});
}

TEST(RunProgramTest, TheWaitStatusIsTheChildsOwn) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunSh("exit 3", Capture::kNothing));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 3);
}

TEST(RunProgramTest, ADeathBySignalIsInTheWaitStatus) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunSh("kill -9 $$", Capture::kNothing));
  ASSERT_TRUE(WIFSIGNALED(run.wait_status));
  EXPECT_EQ(WTERMSIG(run.wait_status), 9);
}

TEST(RunProgramTest, AllOfArgvReachesTheProgram) {
  const std::vector<std::string> argv = {"sh", "-c", "echo $0 $1", "first",
                                         "second"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout));
  EXPECT_EQ(run.output, "first second\n");
}

TEST(RunProgramTest, NothingCapturedIsNoOutput) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunSh("echo out", Capture::kNothing));
  EXPECT_EQ(run.output, "");
}

TEST(RunProgramTest, StdoutCaptureLeavesStderrTheCallers) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunSh("echo out; echo err >&2", Capture::kStdout));
  EXPECT_EQ(run.output, "out\n");
}

TEST(RunProgramTest, OutputCaptureHasBothStreams) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunSh("echo out; echo err >&2", Capture::kOutput));
  EXPECT_EQ(run.output, "out\nerr\n");
}

TEST(RunProgramTest, OutputLargerThanAPipeBufferIsAllRead) {
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunSh("head -c 300000 /dev/zero | tr '\\000' x", Capture::kStdout));
  EXPECT_EQ(run.output.size(), 300000u);
}

TEST(RunProgramTest, AProgramThatCannotBeExecutedExits127) {
  const std::vector<std::string> argv = {"passwd"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/etc/passwd", argv, Capture::kNothing));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 127);
}

TEST(RunProgramTest, TheChildStartsInTheDirectoryGiven) {
  std::vector<std::string> argv = {"sh", "-c", "pwd"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.directory = "/proc"}));
  EXPECT_EQ(run.output, "/proc\n");
}

TEST(RunProgramTest, ADirectoryThatCannotBeEnteredExits127) {
  std::vector<std::string> argv = {"sh", "-c", "exit 0"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kNothing,
                                  {.directory = "/no-such-directory"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 127);
}

// The variables reach the child, a new one and HOME (replaced, if the caller
// has it), and the caller's own environment is as it was: the next child sees
// neither value.
TEST(RunProgramTest, TheChildGetsTheVariablesGivenAndTheCallerDoesNot) {
  std::string script = "echo \"$DCFS_SUBPROCESS_TEST $HOME\"";
  std::vector<std::string> argv = {"sh", "-c", script};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"DCFS_SUBPROCESS_TEST", "added"}, {"HOME", "/replaced"}};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout,
                                  {.environment = environment}));
  EXPECT_EQ(run.output, "added /replaced\n");
  ASSERT_OK_AND_ASSIGN(ProgramRun next, RunSh(script, Capture::kStdout));
  EXPECT_THAT(next.output, Not(HasSubstr("added")));
  EXPECT_THAT(next.output, Not(HasSubstr("/replaced")));
}

// With replace_environment, the variables given are the child's whole
// environment: one of the caller's own does not reach it.
TEST(RunProgramTest, AReplacedEnvironmentIsOnlyTheVariablesGiven) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(setenv("DCFS_SUBPROCESS_CALLERS", "the caller's", 1), 0);
  std::string script =
      "echo \"$DCFS_SUBPROCESS_CALLERS|$DCFS_SUBPROCESS_TEST\"";
  std::vector<std::string> argv = {"sh", "-c", script};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"DCFS_SUBPROCESS_TEST", "given"}};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kStdout,
                 {.environment = environment, .replace_environment = true});
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(unsetenv("DCFS_SUBPROCESS_CALLERS"), 0);
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(run->output, "|given\n");
}

// setenv(3) fails with EINVAL for a name that contains '=': the child must not
// run the program with part of its environment, so it exits 127 like any
// other program that cannot be executed.
TEST(RunProgramTest, AnEnvironmentThatCannotBeSetExits127) {
  std::vector<std::string> argv = {"sh", "-c", "exit 0"};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"DCFS_SUBPROCESS_TEST", "given"}, {"NAME=WITH-EQUALS", "value"}};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kNothing,
                                  {.environment = environment}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 127);
}

// The child has far more output than a socket holds, so it blocks writing it;
// once the read has failed nobody reads, and the child must be told (EPIPE)
// rather than waited for. Without that the wait never ends.
TEST(RunProgramTest, AFailedReadOfPendingOutputStillEndsTheChild) {
  g_read_error = EIO;
  EXPECT_THAT(RunSh("head -c 300000 /dev/zero", Capture::kStdout), Not(IsOk()));
}

TEST(RunProgramTest, TheInputIsTheChildsStandardInputUpToTheEnd) {
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout,
                                  {.input = "first\nsecond\n"}));
  EXPECT_EQ(run.output, "first\nsecond\n");
}

TEST(RunProgramTest, AChildThatNeverReadsItsInputIsNotAnError) {
  std::vector<std::string> argv = {"sh", "-c", "exit 4"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kNothing, {.input = "unread"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 4);
}

TEST(RunProgramTest, InputAndOutputLargerThanSocketBuffersAreBothComplete) {
  // 4 MiB: far more than the buffers of two sockets, so that a parent that sent
  // all of it before it read any output would wait for ever on a cat that
  // waits for it to read.
  constexpr size_t kInputBytes = size_t{4} << 20;
  // Letters in a pattern of the length of a prime, so that a block of the
  // output out of place would show.
  constexpr size_t kLetters = 26;
  constexpr size_t kPrime = 251;
  std::string input(kInputBytes, 'a');
  for (size_t i = 0; i < input.size(); ++i) {
    input[i] = static_cast<char>('a' + ((i % kPrime) % kLetters));
  }
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = input}));
  EXPECT_EQ(run.output, input);
}

TEST(RunProgramTest, EmptyInputIsAnInputAtItsEnd) {
  // The child's standard input is a socket (not the caller's), and at its end.
  std::vector<std::string> argv = {"sh", "-c",
                                   "test -S /proc/self/fd/0 && cat"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = ""}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0);
  EXPECT_EQ(run.output, "");
}

TEST(RunProgramTest, AChildThatHasGoneBeforeAllItsInputWasSentIsNotAnError) {
  // More than a socket buffer, to a child that exits without reading: a send
  // after it is gone fails with EPIPE or ECONNRESET, and no SIGPIPE ends this
  // test's process.
  constexpr size_t kInputBytes = size_t{8} << 20;
  std::string input(kInputBytes, 'x');
  std::vector<std::string> argv = {"sh", "-c", "exit 4"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = input}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 4);
  EXPECT_EQ(run.output, "");
}

// That no child is left unreaped (none is: RunProgram always waits).
void ExpectNoChildLeft() {
  int wait_status = 0;
  auto left = syscalls::waitpid(-1, &wait_status, WNOHANG);
  ASSERT_FALSE(left.ok());
  EXPECT_EQ(StatusToErrno(left.status()), ECHILD);
}

TEST(RunProgramTest, ASendToAChildThatHasGoneWithEconnresetIsItsStatus) {
  g_send_error = ECONNRESET;
  std::vector<std::string> argv = {"sh", "-c", "exit 4"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "unread"}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 4);
}

TEST(RunProgramTest, AnotherErrorOfASendIsReportedAndTheChildIsReaped) {
  g_send_error = ENOBUFS;
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "text"});
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), ENOBUFS);
  ExpectNoChildLeft();
}

TEST(RunProgramTest, APollThatIsInterruptedIsTakenAgain) {
  g_poll_error = EINTR;
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "text"}));
  EXPECT_EQ(run.output, "text");
}

TEST(RunProgramTest, APollThatFailsIsReportedAndTheChildIsReaped) {
  g_poll_error = ENOMEM;
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "text"});
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), ENOMEM);
  ExpectNoChildLeft();
}

TEST(RunProgramTest, ASocketpairThatFailsFailsTheRun) {
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  for (int call : {1, 2}) {
    g_socketpair_countdown = call;
    EXPECT_THAT(
        RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "text"}),
        Not(IsOk()))
        << "socketpair call " << call;
  }
  ExpectNoChildLeft();
}

TEST(RunProgramTest, AForkThatFailsFailsTheRun) {
  g_fork_error = EAGAIN;
  std::vector<std::string> argv = {"sh", "-c", "cat"};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kStdout, {.input = "text"});
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), EAGAIN);
}

TEST(RunProgramTest, AChildWhoseOutputCannotBeRedirectedExits126) {
  g_dup2_error = EBUSY;
  std::vector<std::string> argv = {"sh", "-c", "exit 0"};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kStdout);
  g_dup2_error = 0;
  ASSERT_OK_AND_ASSIGN(ProgramRun done, std::move(run));
  ASSERT_TRUE(WIFEXITED(done.wait_status));
  EXPECT_EQ(WEXITSTATUS(done.wait_status), 126);
}

TEST(RunProgramTest, AChildWhoseInputCannotBeRedirectedExits126) {
  // With nothing captured the output is not redirected: the input's dup2 is
  // the one that fails.
  g_dup2_error = EBUSY;
  std::vector<std::string> argv = {"sh", "-c", "exit 0"};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kNothing, {.input = "text"});
  g_dup2_error = 0;
  ASSERT_OK_AND_ASSIGN(ProgramRun done, std::move(run));
  ASSERT_TRUE(WIFEXITED(done.wait_status));
  EXPECT_EQ(WEXITSTATUS(done.wait_status), 126);
}

// What a caller of ProgramSetting::forwarded_signals has: SIGTERM blocked,
// unblocked again at the end of the test, and the signalfd that yields it.
class BlockedSigterm {
 public:
  BlockedSigterm() {
    sigemptyset(&set_);
    sigaddset(&set_, SIGTERM);
    EXPECT_THAT(syscalls::pthread_sigmask(SIG_BLOCK, set_), IsOk());
    absl::StatusOr<FileDescriptor> made = syscalls::signalfd(set_);
    EXPECT_THAT(made, IsOk());
    if (made.ok()) signals_ = *std::move(made);
  }
  ~BlockedSigterm() {
    syscalls::pthread_sigmask(SIG_UNBLOCK, set_).IgnoreError();
  }
  BlockedSigterm(const BlockedSigterm &) = delete;
  BlockedSigterm &operator=(const BlockedSigterm &) = delete;
  BlockedSigterm(BlockedSigterm &&) = delete;
  BlockedSigterm &operator=(BlockedSigterm &&) = delete;
  const FileDescriptor *signals() const { return &signals_; }
  // Pends the signal, as if it had come to this process while no child ran.
  static void Send() {
    EXPECT_THAT(syscalls::kill(syscalls::getpid(), SIGTERM), IsOk());
  }

 private:
  sigset_t set_{};
  FileDescriptor signals_;
};

// A signal that is pending, as it is between two children, is sent to the next
// child as soon as RunProgram waits for it: the child ends of SIGTERM. Neither
// order of the child's start and the signal matters (the child has the
// default action from its first instruction).
TEST(RunProgramTest, AForwardedSignalThatWasPendingReachesTheChildWhenItRuns) {
  BlockedSigterm sigterm;
  BlockedSigterm::Send();
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh",
                 std::vector<std::string>{"sh", "-c", "exec sleep 1000"},
                 Capture::kNothing, {.forwarded_signals = sigterm.signals()}));
  ASSERT_TRUE(WIFSIGNALED(run.wait_status));
  EXPECT_EQ(WTERMSIG(run.wait_status), SIGTERM);
}

TEST(RunProgramTest, AForwardedSignalReachesAChildWhoseOutputIsRead) {
  BlockedSigterm sigterm;
  BlockedSigterm::Send();
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh",
                 std::vector<std::string>{"sh", "-c", "exec sleep 1000"},
                 Capture::kStdout, {.forwarded_signals = sigterm.signals()}));
  ASSERT_TRUE(WIFSIGNALED(run.wait_status));
  EXPECT_EQ(WTERMSIG(run.wait_status), SIGTERM);
}

// The child inherits the caller's blocked signals through exec(3): it has
// none blocked (a SigBlk of zero in /proc/PID/status).
TEST(RunProgramTest, TheChildOfForwardedSignalsStartsWithNoneBlocked) {
  BlockedSigterm sigterm;
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram(
          "/bin/grep",
          std::vector<std::string>{"grep", "SigBlk", "/proc/self/status"},
          Capture::kStdout, {.forwarded_signals = sigterm.signals()}));
  EXPECT_EQ(run.output, "SigBlk:\t0000000000000000\n");
}

// The retried poll still forwards: the child, which ends only by the signal,
// gets the one that was pending (were the interrupted poll the end of the
// forwarding, it would never end).
TEST(RunProgramTest, APollThatIsInterruptedWhileForwardingIsTakenAgain) {
  BlockedSigterm sigterm;
  BlockedSigterm::Send();
  g_poll_error = EINTR;
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunSh("exec sleep 1000", Capture::kNothing, sigterm.signals()));
  ASSERT_TRUE(WIFSIGNALED(run.wait_status)) << run.wait_status;
  EXPECT_EQ(WTERMSIG(run.wait_status), SIGTERM);
}

// With no way to watch for the exit the child is still waited for, and its
// own status is what the caller gets.
TEST(RunProgramTest, APollThatFailsWhileForwardingStillWaitsForTheChild) {
  BlockedSigterm sigterm;
  g_poll_error = ENOMEM;
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunSh("exit 5", Capture::kNothing, sigterm.signals()));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
  ExpectNoChildLeft();
}

// A child that the signals cannot be sent to (no pidfd for it) is killed, not
// left to run unsignalled, and waited for.
TEST(RunProgramTest, ADescriptorThatCannotBeOpenedForTheChildFailsTheRun) {
  BlockedSigterm sigterm;
  ASSERT_OK_AND_ASSIGN(struct rlimit before,
                       syscalls::getrlimit(RLIMIT_NOFILE));
  // chosen: a limit the guest's open descriptors are well below.
  constexpr rlim_t kLimit = 64;
  struct rlimit limit = before;
  limit.rlim_cur = kLimit;
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, limit), IsOk());
  // The table full, as far as the limit lets it be: the pidfd has no room.
  std::vector<FileDescriptor> filling;
  auto open_null = [] {
    return BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDONLY);
  };
  for (absl::StatusOr<FileDescriptor> opened = open_null(); opened.ok();
       opened = open_null()) {
    filling.push_back(*std::move(opened));
  }
  absl::StatusOr<ProgramRun> run =
      RunSh("exec sleep 1000", Capture::kNothing, sigterm.signals());
  filling.clear();
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, before), IsOk());
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), EMFILE);
  ExpectNoChildLeft();
}

TEST(ReadAllTest, ReadsEverythingUpToTheEnd) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  const std::string text(10000, 'z');
  ASSERT_THAT(syscalls::send(pair.first, text.data(), text.size(), 0), IsOk());
  pair.first.Close().IgnoreError();
  EXPECT_THAT(ReadAll(pair.second), ::absl_testing::IsOkAndHolds(text));
}

TEST(ReadAllTest, AFailedReadIsReturnedNotTakenForTheEnd) {
  // Reading a directory fails with EISDIR.
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       syscalls::open("/", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ReadAll(dir), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
