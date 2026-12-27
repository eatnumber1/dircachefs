// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the helper that runs a program and reads its output, over the
// programs the guest has (busybox's).
#include "bedrock/subprocess.h"

#include <bits/types/sigset_t.h>
#include <fcntl.h>
// sigemptyset and the SIG* names are declared here, not in <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
// WIFEXITED, WEXITSTATUS, WIFSIGNALED and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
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
int __real_getppid();
int __real_kill(int pid, int sig);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_read) __wrap_read;
decltype(__real_send) __wrap_send;
decltype(__real_poll) __wrap_poll;
decltype(__real_socketpair) __wrap_socketpair;
decltype(__real_fork) __wrap_fork;
decltype(__real_dup2) __wrap_dup2;
decltype(__real_getppid) __wrap_getppid;
decltype(__real_kill) __wrap_kill;
}

namespace {

// What a failed libc call returns, with its error in errno.
int Fails(int error) {
  errno = error;
  return -1;
}

// The error the next send of a signal through a pidfd answers with (0: the
// real call), and the fifo the child is waiting to read: a fake that stands
// in the way of the signal's forwarding writes a line to it first, so that
// the child ends only after that point, with no wait for a time.
int g_signal_error = 0;
std::string_view g_signal_fifo;

// Lets the child that waits on g_signal_fifo go on.
void ReleaseTheChild() {
  // Opens when the child opens the fifo to read.
  absl::StatusOr<dcfs::FileDescriptor> fifo =
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, g_signal_fifo, O_WRONLY);
  constexpr std::string_view kLine = "go\n";
  if (fifo.ok()) {
    EXPECT_THAT(dcfs::BackingWrite(*fifo, kLine.data(), kLine.size()),
                ::absl_testing::IsOk());
  } else {
    ADD_FAILURE() << fifo.status();
  }
}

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
// The parent the next calls of getppid answer with (0: the real call).
int g_getppid_answer = 0;
// The error the next kill answers with, the child not killed (0: the real
// call).
int g_kill_error = 0;
// The error the pthread_sigmask the child makes answers with (0: the real
// call).
int g_sigmask_error = 0;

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
    if (!g_signal_fifo.empty()) ReleaseTheChild();
    return Fails(std::exchange(g_read_error, 0));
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
    return Fails(std::exchange(g_send_error, 0));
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
    return Fails(std::exchange(g_poll_error, 0));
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
    return Fails(EMFILE);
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
    return Fails(std::exchange(g_fork_error, 0));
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
    return Fails(g_dup2_error);
  }
  return __real_dup2(oldfd, newfd);
}
int __wrap_kill(int pid, int sig) {
  if (g_kill_error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "kill"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return Fails(std::exchange(g_kill_error, 0));
  }
  return __real_kill(pid, sig);
}
int __wrap_getppid() {
  if (g_getppid_answer != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "getppid"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return g_getppid_answer;
  }
  return __real_getppid();
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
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

// The child ends only when its first line has reached the caller, who then
// writes to the FIFO the child waits on.
TEST(RunProgramTest, OutputReachesTheCallerWhileTheChildRuns) {
  std::string fifo = absl::StrCat(testing::TempDir(), "/seen.fifo");
  std::vector<std::string> argv = {
      "sh", "-c", R"(mkfifo "$0"; echo first; cat "$0")", fifo};
  std::string seen;
  std::vector<absl::Status> written;  // what the write to the FIFO returned
  auto on_output = [&](std::string_view piece) {
    seen.append(piece);
    if (seen == "first\n") {
      written.push_back(WriteStringToFile(fifo, "second\n"));
    }
  };
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kStdout, {.on_output = on_output}));
  EXPECT_THAT(written, testing::ElementsAre(IsOk()));
  EXPECT_EQ(run.output, "first\nsecond\n");
  EXPECT_EQ(seen, run.output);
}

// The program leaves another behind that has its output, as a mount leaves a
// daemon: that one waits on the FIFO, which only this test opens again, after
// RunProgram has returned.
TEST(RunProgramTest, OutputCanEndWithTheChild) {
  std::string fifo = absl::StrCat(testing::TempDir(), "/left.fifo");
  std::vector<std::string> argv = {
      "sh", "-c", R"(mkfifo "$0"; cat "$0" & echo said; exit 3)", fifo};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout,
                                  {.output_ends_with_child = true}));
  EXPECT_EQ(run.output, "said\n");
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 3);
  EXPECT_THAT(WriteStringToFile(fifo, ""), IsOk());
}

// All that the child wrote is there, however late it is read: the first piece
// is not taken before the child has ended (the FIFO has no writer then).
TEST(RunProgramTest, NoOutputIsLostWhenTheChildEnds) {
  std::string fifo = absl::StrCat(testing::TempDir(), "/end.fifo");
  // chosen: many reads of RunProgram, and less than the socket holds, since
  // nothing reads it meanwhile.
  constexpr size_t kBytes = 50000;
  std::vector<std::string> argv = {
      "sh", "-c",
      R"(mkfifo "$0"; echo; exec 3>"$0"; head -c "$1" /dev/zero; exit 0)", fifo,
      absl::StrCat(kBytes)};
  bool waited = false;
  auto wait_for_the_end = [&](std::string_view) {
    if (std::exchange(waited, true)) return;
    EXPECT_THAT(ReadFileToString(fifo), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout,
                                  {.on_output = wait_for_the_end,
                                   .output_ends_with_child = true}));
  EXPECT_EQ(run.output.size(), kBytes + 1);
}

// Nor does RunProgram go on for as long as the process left behind writes.
TEST(RunProgramTest, OutputEndsWithTheChildThoughAnotherStillWrites) {
  std::vector<std::string> argv = {"sh", "-c", "cat /dev/zero & exit 3"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/sh", argv, Capture::kStdout,
                                  {.output_ends_with_child = true}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 3);
}

// The process left behind has the input too (by way of 3, as a shell gives a
// background command /dev/null for 0), and reads none of it.
TEST(RunProgramTest, InputEndsWithTheChildToo) {
  std::string fifo = absl::StrCat(testing::TempDir(), "/input.fifo");
  std::vector<std::string> argv = {
      "sh", "-c", R"(mkfifo "$0"; exec 3<&0; cat "$0" <&3 3<&- & exit 3)",
      fifo};
  // chosen: more than the socket holds.
  constexpr size_t kInputBytes = 1048576;
  std::string input(kInputBytes, 'x');
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kNothing,
                 {.input = input, .output_ends_with_child = true}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 3);
  EXPECT_THAT(WriteStringToFile(fifo, ""), IsOk());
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

// A name the environment cannot hold (empty, with '=' or with a NUL) is the
// error of RunProgram, before any child is made: not a program that exits 127
// with part of its environment.
TEST(RunProgramTest, AVariableNameThatCannotBeOneIsAnErrorOfTheRun) {
  std::vector<std::string> argv = {"sh", "-c", "exit 0"};
  for (std::string_view name :
       {std::string_view("NAME=WITH-EQUALS"), std::string_view(""),
        std::string_view("A\0B", 3)}) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"DCFS_SUBPROCESS_TEST", "given"}, {std::string(name), "value"}};
    EXPECT_THAT(RunProgram("/bin/sh", argv, Capture::kNothing,
                           {.environment = environment}),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("name is empty or has")))
        << name;
    EXPECT_THAT(
        RunProgram("/bin/sh", argv, Capture::kNothing,
                   {.environment = environment, .replace_environment = true}),
        StatusIs(absl::StatusCode::kInvalidArgument))
        << name;
  }
}

// A name given twice is the last value (setenv(3) set them in order), and a
// variable the caller has is replaced, not set beside its own.
TEST(RunProgramTest, ARepeatedVariableIsTheLastGivenAndReplacesTheCallers) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(setenv("DCFS_SUBPROCESS_CALLERS", "the caller's", 1), 0);
  std::vector<std::string> argv = {
      "sh", "-c",
      "echo \"$DCFS_SUBPROCESS_TEST|$DCFS_SUBPROCESS_CALLERS\"; env | grep -c "
      "'^DCFS_SUBPROCESS_CALLERS='"};
  std::vector<std::pair<std::string, std::string>> environment = {
      {"DCFS_SUBPROCESS_TEST", "first"},
      {"DCFS_SUBPROCESS_CALLERS", "replaced once"},
      {"DCFS_SUBPROCESS_TEST", "second"},
      {"DCFS_SUBPROCESS_CALLERS", "replaced twice"}};
  absl::StatusOr<ProgramRun> run = RunProgram("/bin/sh", argv, Capture::kStdout,
                                              {.environment = environment});
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(unsetenv("DCFS_SUBPROCESS_CALLERS"), 0);
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(run->output, "second|replaced twice\n1\n");
}

// clearenv(3) leaves environ null, and the old child's execv took that as an
// empty environment; RunProgram must too. Puts the pointer back at the end of
// the scope, so that no other test sees it.
class NullEnvironment {
 public:
  NullEnvironment() { std::swap(environ, saved_); }
  ~NullEnvironment() { std::swap(environ, saved_); }
  NullEnvironment(const NullEnvironment &) = delete;
  NullEnvironment &operator=(const NullEnvironment &) = delete;
  NullEnvironment(NullEnvironment &&) = delete;
  NullEnvironment &operator=(NullEnvironment &&) = delete;

 private:
  decltype(environ) saved_ = nullptr;
};

TEST(RunProgramTest, ACallerWhoseEnvironIsNullGivesTheChildAnEmptyOne) {
  // busybox's env applet, which prints its environment and adds none.
  std::vector<std::string> argv = {"env"};
  std::vector<std::pair<std::string, std::string>> only = {{"DCFS_ONLY", "1"}};
  NullEnvironment null_environment;
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/env", argv, Capture::kStdout);
  absl::StatusOr<ProgramRun> with_one =
      RunProgram("/bin/env", argv, Capture::kStdout, {.environment = only});
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(run->output, "");
  ASSERT_THAT(with_one, IsOk());
  EXPECT_EQ(with_one->output, "DCFS_ONLY=1\n");
}

// Threads that each pass a variable of their own get it back, each its
// own. The old child called setenv(3) after the fork, and a fork that caught
// a lock another thread held could hang it; nothing a test can make happen
// without an interleaving shows that, so this one passes with the old code
// as well, and only holds the new behaviour: every child's environment is
// made before its fork.
TEST(RunProgramTest, ThreadsThatEachPassAVariableGetTheirOwnBack) {
  constexpr int kThreads = 4;
  constexpr int kRunsEach = 3;
  std::vector<std::string> results(kThreads);
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([t, &results] {
      std::vector<std::string> argv = {"sh", "-c", "echo \"$DCFS_THREAD_VAR\""};
      for (int run = 0; run < kRunsEach; ++run) {
        std::string value = absl::StrCat("thread-", t, "-run-", run);
        std::vector<std::pair<std::string, std::string>> environment = {
            {"DCFS_THREAD_VAR", value}};
        absl::StatusOr<ProgramRun> done = RunProgram(
            "/bin/sh", argv, Capture::kStdout, {.environment = environment});
        if (!done.ok() || done->output != absl::StrCat(value, "\n")) return;
        results[static_cast<size_t>(t)] = value;
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
  for (int t = 0; t < kThreads; ++t) {
    EXPECT_EQ(results[static_cast<size_t>(t)],
              absl::StrCat("thread-", t, "-run-", kRunsEach - 1));
  }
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
    EXPECT_THAT(syscalls::pthread_sigmask(SIG_UNBLOCK, set_), IsOk());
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

// A child that cannot unblock its signals does not run the program, as when
// its credentials are refused. The fake is armed once the signals are blocked,
// so that the fork inherits it.
TEST(RunProgramTest, AChildThatCannotUnblockItsSignalsExits127) {
  BlockedSigterm sigterm;
  g_sigmask_error = EINVAL;
  absl::StatusOr<ProgramRun> run =
      RunSh("exit 0", Capture::kNothing, sigterm.signals());
  g_sigmask_error = 0;
  ASSERT_OK_AND_ASSIGN(ProgramRun done, std::move(run));
  ASSERT_TRUE(WIFEXITED(done.wait_status));
  EXPECT_EQ(WEXITSTATUS(done.wait_status), 127);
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
// own status is what the caller gets; the one line in the log says that the
// signals are no longer forwarded, for which process and why.
TEST(RunProgramTest, APollThatFailsWhileForwardingStillWaitsForTheChild) {
  BlockedSigterm sigterm;
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, _,
                       AllOf(HasSubstr("no longer forwarded to process"),
                             HasSubstr("ENOMEM"))))
      .Times(1);
  log.StartCapturingLogs();
  g_poll_error = ENOMEM;
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunSh("exit 5", Capture::kNothing, sigterm.signals()));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
  ExpectNoChildLeft();
}

// The run of `script` with the descriptor table full as far as the limit lets
// it be, so that the pidfd for the child has no room (EMFILE).
absl::StatusOr<ProgramRun> RunWithNoRoomForAPidfd(
    const std::string &script, const ProgramSetting &setting) {
  absl::StatusOr<struct rlimit> before = syscalls::getrlimit(RLIMIT_NOFILE);
  if (!before.ok()) return before.status();
  // chosen: a limit the guest's open descriptors are well below.
  constexpr rlim_t kLimit = 64;
  struct rlimit limit = *before;
  limit.rlim_cur = kLimit;
  RETURN_IF_ERROR(syscalls::setrlimit(RLIMIT_NOFILE, limit));
  std::vector<FileDescriptor> filling;
  auto open_null = [] {
    return BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  };
  for (absl::StatusOr<FileDescriptor> opened = open_null(); opened.ok();
       opened = open_null()) {
    filling.push_back(*std::move(opened));
  }
  std::vector<std::string> argv = {"sh", "-c", script};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kNothing, setting);
  filling.clear();
  RETURN_IF_ERROR(syscalls::setrlimit(RLIMIT_NOFILE, *before));
  return run;
}

// A child that the signals cannot be sent to (no pidfd for it) is killed, not
// left to run unsignalled, and waited for.
TEST(RunProgramTest, ADescriptorThatCannotBeOpenedForTheChildFailsTheRun) {
  BlockedSigterm sigterm;
  absl::StatusOr<ProgramRun> run = RunWithNoRoomForAPidfd(
      "exec sleep 1000", {.forwarded_signals = sigterm.signals()});
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), EMFILE);
  ExpectNoChildLeft();
}

// Nor is one whose end is the output's, which nothing would read.
TEST(RunProgramTest, ADescriptorThatCannotBeOpenedForTheEndFailsTheRun) {
  absl::StatusOr<ProgramRun> run = RunWithNoRoomForAPidfd(
      "exec sleep 1000", {.output_ends_with_child = true});
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), EMFILE);
  ExpectNoChildLeft();
}

// When the child cannot be killed either, nothing bounds the wait: it runs on
// unsignalled and is waited for until it ends, which the error says, with both
// statuses.
TEST(RunProgramTest, AChildThatCannotBeKilledEitherIsWaitedForUntilItEnds) {
  BlockedSigterm sigterm;
  g_kill_error = EPERM;
  absl::StatusOr<ProgramRun> run = RunWithNoRoomForAPidfd(
      "exit 5", {.forwarded_signals = sigterm.signals()});
  g_kill_error = 0;
  ASSERT_FALSE(run.ok());
  EXPECT_EQ(StatusToErrno(run.status()), EMFILE);
  EXPECT_THAT(absl::StrCat(run.status()),
              AllOf(HasSubstr("pidfd_open"), HasSubstr("not killed"),
                    HasSubstr("waited for until it ends"),
                    HasSubstr("Operation not permitted")));
  ExpectNoChildLeft();
}

// chosen: numbers of a user the guest has no passwd entry for, as CI's runner
// user has none in a test's tree, and a group of another number.
constexpr ChildCredentials kOtherUser = {.uid = 1001, .gid = 1002};

// The user ChildCredentials names, as the program sees it: no passwd entry is
// needed, and the groups the caller had are gone (the caller is root, and root
// is in group 0).
TEST(RunProgramTest, TheChildBecomesTheUserGivenWithNoOtherGroup) {
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh",
                 std::vector<std::string>{"sh", "-c",
                                          "echo $(id -u) $(id -g) $(id -G)"},
                 Capture::kStdout, {.credentials = kOtherUser}));
  EXPECT_EQ(run.output, "1001 1002 1002\n");
}

// A caller that may not change credentials gets a child that does not run:
// here an ordinary user, in a child of the test, whose exit status is the
// RunProgram's child's.
TEST(RunProgramTest, ACredentialChangeThatIsRefusedExits127) {
  // chosen: a status RunProgram never gives, for a middle process that did not
  // get to run it.
  constexpr int kNotRun = 125;
  ASSERT_OK_AND_ASSIGN(pid_t middle, syscalls::fork());
  if (middle == 0) {
    int status = kNotRun;
    constexpr uid_t kOrdinary = 1000;
    if (syscalls::setresgid(kOrdinary, kOrdinary, kOrdinary).ok() &&
        syscalls::setresuid(kOrdinary, kOrdinary, kOrdinary).ok()) {
      absl::StatusOr<ProgramRun> run =
          RunProgram("/bin/sh", std::vector<std::string>{"sh", "-c", "exit 0"},
                     Capture::kNothing, {.credentials = kOtherUser});
      if (run.ok() && WIFEXITED(run->wait_status)) {
        status = WEXITSTATUS(run->wait_status);
      }
    }
    syscalls::_exit(status);
  }
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(middle, &wait_status, 0), IsOk());
  ASSERT_TRUE(WIFEXITED(wait_status));
  EXPECT_EQ(WEXITSTATUS(wait_status), 127);
}

// A path removed, one that is not there already no failure.
void UnlinkIfThere(const std::string &path) {
  absl::Status removed = syscalls::unlink(path);
  if (!removed.ok()) EXPECT_EQ(StatusToErrno(removed), ENOENT) << removed;
}

// A fifo that anyone may open, made in /tmp.
absl::StatusOr<std::string> MakeFifo(const std::string &name) {
  // chosen: rw for everyone, for a child that is not the test's user.
  constexpr mode_t kFifoMode = 0666;
  std::string path = "/tmp/" + name;
  UnlinkIfThere(path);
  RETURN_IF_ERROR(BackingMknodat(DirFd::kCwd, path, S_IFIFO | kFifoMode, 0));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, kFifoMode, 0));
  return path;
}

// A signal that cannot be sent to the child is said in the log once, with the
// signal and the process, and the run goes on: the child ends by itself and
// its own status is what the caller gets. The fake of the send makes the
// child, which reads a fifo until the send has happened, wait for it.
class ForwardedSignalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(fifo_, MakeFifo("forward-fails-go"));
    g_signal_fifo = fifo_;
  }
  void TearDown() override {
    g_signal_error = 0;
    g_signal_fifo = {};
    UnlinkIfThere(fifo_);
  }
  // The signal a failed read left pending, taken: unblocked at the end of the
  // test, it would end the test's own process.
  void TakeThePendingSignal() {
    EXPECT_THAT(syscalls::signalfd_read(*sigterm_.signals()),
                ::absl_testing::IsOkAndHolds(SIGTERM));
  }
  // The child ends after the fake that stands in the way has run.
  absl::StatusOr<ProgramRun> RunWithASignalPending(
      Capture capture = Capture::kNothing) {
    BlockedSigterm::Send();
    return RunSh("read go < " + fifo_ + "; echo out; exit 5", capture,
                 sigterm_.signals());
  }
  BlockedSigterm sigterm_;
  std::string fifo_;
};

TEST_F(ForwardedSignalTest, ASendThatFailsIsLoggedAndTheChildsStatusReturned) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log,
              Log(absl::LogSeverity::kError, _,
                  AllOf(HasSubstr("Could not forward signal 15 to process"),
                        HasSubstr("pidfd_send_signal"))))
      .Times(1);
  log.StartCapturingLogs();
  g_signal_error = EPERM;
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunWithASignalPending());
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
}

// A child that was reaped already is not there to signal (ESRCH): nothing is
// lost, and nothing is logged.
TEST_F(ForwardedSignalTest, AChildThatHasGoneIsNoFailureAndIsNotLogged) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(_, _, _)).Times(0);
  log.StartCapturingLogs();
  g_signal_error = ESRCH;
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunWithASignalPending());
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
}

// A signal that cannot be read from the signalfd is lost, which the log says
// once, with the process, and the forwarding ends there: the signalfd stays
// ready, so going on would read it again and again. The child is waited for
// and its own status returned.
TEST_F(ForwardedSignalTest,
       AReadOfTheSignalThatFailsEndsTheForwardingWithOneLine) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, _,
                       AllOf(HasSubstr("no longer forwarded to process"),
                             HasSubstr("signalfd read"))))
      .Times(1);
  log.StartCapturingLogs();
  g_read_error = EIO;
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunWithASignalPending());
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
  TakeThePendingSignal();
}

// The same while the output is read: the forwarding ends, the output is all
// read and the child's status is returned. The signal is the first thing read
// (the output comes only after the fake has let the child go on).
TEST_F(ForwardedSignalTest, AReadOfTheSignalThatFailsWhileOutputIsReadEndsIt) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, _,
                       AllOf(HasSubstr("no longer forwarded to process"),
                             HasSubstr("signalfd read"))))
      .Times(1);
  log.StartCapturingLogs();
  g_read_error = EIO;
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunWithASignalPending(Capture::kStdout));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 5);
  EXPECT_EQ(run.output, "out\n");
  TakeThePendingSignal();
}

// What the kernel does with a child that has exited but is not waited for (it
// takes the signal) and with one that was waited for (ESRCH), which is why
// the zombie's case is no failure and ESRCH is not logged: no wrapper, the
// real calls.
TEST(PidfdSignalTest, AZombieTakesTheSignalAndAReapedChildIsEsrch) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(child));
  std::array<syscalls::PollEntry, 1> exited{{{.fd = pidfd, .events = POLLIN}}};
  ASSERT_THAT(syscalls::poll(exited, absl::InfiniteDuration()), IsOk());
  EXPECT_THAT(syscalls::pidfd_send_signal(pidfd, SIGTERM), IsOk());
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_send_signal(pidfd, SIGTERM)), ESRCH);
}

// The child of a caller that is gone before it asks to die with it does not
// run: the parent it has is not the caller that called RunProgram.
TEST(RunProgramTest, ADieWithCallerChildWhoseCallerHasGoneDoesNotRun) {
  g_getppid_answer = 1;
  // Reset whether or not the run succeeds: a failed one must not leave the
  // answer for the next test.
  absl::Cleanup reset = [] { g_getppid_answer = 0; };
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", std::vector<std::string>{"sh", "-c", "exit 0"},
                 Capture::kNothing, {.die_with_caller = true}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 127);
}

// What the die-with-caller test leaves in /tmp is removed.
class DieWithCallerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    for (const std::string &path : {pid_fifo_, go_fifo_, survived_}) {
      UnlinkIfThere(path);
    }
  }
  std::string pid_fifo_ = "/tmp/die-with-caller-pid";
  std::string go_fifo_ = "/tmp/die-with-caller-go";
  std::string survived_ = "/tmp/die-with-caller-survived";
};

// The caller ends by SIGKILL, which no handler sees: the program it ran, as
// another user, goes with it. The order of the credential change and the
// request is what shows (the change clears it). The program tells its pid
// through a fifo, then waits to be told to go on, and says it did in a file;
// the test kills the caller, tells the program to go on, and waits for the
// program's pidfd, which polls readable however it ended. A program that was
// not killed goes on and leaves the file, so the test fails when it should. A
// program that never runs (a refused change) ends the caller, whose pidfd the
// test waits on beside the fifo: no wait is for what may not come.
TEST_F(DieWithCallerTest, TheChildIsKilledWhenTheCallerIsKilled) {
  ASSERT_THAT(MakeFifo("die-with-caller-pid"), IsOk());
  ASSERT_THAT(MakeFifo("die-with-caller-go"), IsOk());
  UnlinkIfThere(survived_);
  // Read-write, so that opening it waits for no writer.
  ASSERT_OK_AND_ASSIGN(FileDescriptor reading,
                       BackingOpenat(DirFd::kCwd, pid_fifo_, O_RDWR));
  ASSERT_OK_AND_ASSIGN(pid_t caller, syscalls::fork());
  if (caller == 0) {
    bool ran = RunProgram("/bin/sh",
                          std::vector<std::string>{
                              "sh", "-c",
                              "echo $$ > " + pid_fifo_ + "; read go < " +
                                  go_fifo_ + "; echo yes > " + survived_},
                          Capture::kNothing,
                          {.credentials = kOtherUser, .die_with_caller = true})
                   .ok();
    // No EXPECT here: this is the forked caller, whose failures nobody sees.
    syscalls::_exit(ran ? 0 : 1);
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor caller_fd, syscalls::pidfd_open(caller));
  std::array<syscalls::PollEntry, 2> told{
      {{.fd = reading, .events = POLLIN}, {.fd = caller_fd, .events = POLLIN}}};
  ASSERT_THAT(syscalls::poll(told, absl::InfiniteDuration()), IsOk());
  ASSERT_NE(told[0].revents, 0) << "the caller ended before the program told";
  // chosen: room for a pid and its newline.
  constexpr size_t kPidBytes = 16;
  std::array<char, kPidBytes> text = {};
  ASSERT_OK_AND_ASSIGN(size_t read,
                       BackingRead(reading, text.data(), text.size()));
  pid_t program = 0;
  ASSERT_TRUE(absl::SimpleAtoi(std::string_view(text.data(), read), &program));
  ASSERT_THAT(syscalls::kill(caller, SIGKILL), IsOk());
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(caller, &wait_status, 0), IsOk());
  // Read-write, so that opening it waits for no reader, and kept open while
  // the program may read: what is written stays in the fifo.
  ASSERT_OK_AND_ASSIGN(FileDescriptor go,
                       BackingOpenat(DirFd::kCwd, go_fifo_, O_RDWR));
  constexpr std::string_view kGo = "go\n";
  ASSERT_THAT(BackingWrite(go, kGo.data(), kGo.size()), IsOk());
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(program);
  if (pidfd.ok()) {
    std::array<syscalls::PollEntry, 1> entry{
        {{.fd = *pidfd, .events = POLLIN}}};
    ASSERT_THAT(syscalls::poll(entry, absl::InfiniteDuration()), IsOk());
  } else {
    EXPECT_EQ(StatusToErrno(pidfd.status()), ESRCH);
  }
  EXPECT_FALSE(BackingFstatat(DirFd::kCwd, survived_).ok());
}

TEST(ReadAllTest, ReadsEverythingUpToTheEnd) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  const std::string text(10000, 'z');
  ASSERT_THAT(syscalls::send(pair.first, text.data(), text.size(), 0), IsOk());
  ASSERT_THAT(pair.first.Close(), IsOk());
  EXPECT_THAT(ReadAll(pair.second), ::absl_testing::IsOkAndHolds(text));
}

TEST(ReadAllTest, AFailedReadIsReturnedNotTakenForTheEnd) {
  // Reading a directory fails with EISDIR.
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       syscalls::open("/", O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(ReadAll(dir), Not(IsOk()));
}

}  // namespace

// The send of a signal through a pidfd, by its mangled name, as the fault
// tests of third_party/pynfs wrap it: an error armed, the fifo written first.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names
absl::Status RealPidfdSignal(const FileDescriptor &fd, int signal) asm(
    "__real__ZN7bedrock8syscalls17pidfd_send_signalERKNS_14FileDescriptorEi");
absl::Status WrapPidfdSignal(const FileDescriptor &fd, int signal) asm(
    "__wrap__ZN7bedrock8syscalls17pidfd_send_signalERKNS_14FileDescriptorEi");
// NOLINTEND(misc-use-internal-linkage)

absl::Status WrapPidfdSignal(const FileDescriptor &fd, int signal) {
  if (g_signal_error == 0) return RealPidfdSignal(fd, signal);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls17pidfd_send_signalERKNS_14FileDescriptorEi"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  ReleaseTheChild();
  return ErrnoToStatus(std::exchange(g_signal_error, 0), "pidfd_send_signal");
}

// The same for pthread_sigmask, which the child makes (the parent's copy of
// the armed error is reset by the test, after the run).
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names
absl::Status RealSigmask(int how, const sigset_t &set) asm(
    "__real__ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t");
absl::Status WrapSigmask(int how, const sigset_t &set) asm(
    "__wrap__ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t");
// NOLINTEND(misc-use-internal-linkage)

absl::Status WrapSigmask(int how, const sigset_t &set) {
  if (g_sigmask_error == 0) return RealSigmask(how, set);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  return ErrnoToStatus(g_sigmask_error, "pthread_sigmask");
}

}  // namespace dcfs
