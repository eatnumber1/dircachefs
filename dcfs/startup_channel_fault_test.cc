// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Step 15.2: ForkDaemon's parent side and its failure paths: a daemon that
// reports ready, one that reports a failure, one that dies without a word
// (exiting or killed), and one that cannot detach (a link-time wrap of
// setsid fails it); the daemon's own failures, a send that fails or stops
// short and a close that fails (wraps of sendmsg and close, set in the daemon's
// process only); and the wrapper's own, a read of the channel and a wait for
// the daemon (wraps of recvmsg and waitpid, set in the wrapper's process only).
// The forked child is the "daemon": it runs `body` and exits. The wrapper is a
// process of its own, since ForkDaemon exits in it (step 26.14f). A target of
// its own because of the wrap (BUILD.bazel).

#include <bits/types/struct_iovec.h>
#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/startup_channel.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

extern "C" pid_t __real_setsid();
extern "C" ssize_t __real_recvmsg(int fd, struct msghdr *absl_nonnull message,
                                  int flags);
extern "C" pid_t __real_waitpid(pid_t pid, int *wstatus, int options);
extern "C" ssize_t __real_sendmsg(int fd,
                                  const struct msghdr *absl_nonnull message,
                                  int flags);
extern "C" int __real_close(int fd);
// The prototype of each function the linker's --wrap calls instead.
extern "C" decltype(__real_setsid) __wrap_setsid;
extern "C" decltype(__real_recvmsg) __wrap_recvmsg;
extern "C" decltype(__real_waitpid) __wrap_waitpid;
extern "C" decltype(__real_sendmsg) __wrap_sendmsg;
extern "C" decltype(__real_close) __wrap_close;

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

bool g_setsid_fails = false;
// Set in the wrapper's process only (RunWrapper's `fault`): the test's own
// reads and waits are not failed.
bool g_read_fails = false;
bool g_waitpid_fails = false;
// Whether a wait that has returned is an ERROR line of its own (kWaited).
bool g_waits_are_said = false;
// Set in the daemon's process only, by a test's body: its next send fails
// or sends one byte or answers ECONNRESET, its next close fails after it
// closed.
enum class SendFault { kNone, kFails, kShort, kReset };
SendFault g_send_fault = SendFault::kNone;
bool g_close_fails = false;

// What a fake of a libc call returns: -1, with the error in errno.
int Fails(int error) {
  errno = error;
  return -1;
}

// A fault of the wrapper's own process.
enum class WrapperFault { kNone, kRead, kWaitpid };

// The ERROR line that __wrap_waitpid adds once a wait of the wrapper's has
// returned, where a test asks for it.
constexpr std::string_view kWaited = "the wrapper waited for the daemon";

// Sends each ERROR line to a descriptor (the test's end of a socket pair),
// ended by a NUL: a line's message may span lines (a whole Status, with its
// source location trace). The wrapper's process exits inside ForkDaemon, so
// nothing in it can hand the lines back afterwards.
class ErrorLinesTo : public absl::LogSink {
 public:
  explicit ErrorLinesTo(const FileDescriptor &fd ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : fd_(fd) {
    absl::AddLogSink(this);
  }
  ErrorLinesTo(const ErrorLinesTo &) = delete;
  ErrorLinesTo &operator=(const ErrorLinesTo &) = delete;
  ErrorLinesTo(ErrorLinesTo &&) = delete;
  ErrorLinesTo &operator=(ErrorLinesTo &&) = delete;
  ~ErrorLinesTo() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() < absl::LogSeverity::kError) return;
    std::string line(entry.text_message());
    line.push_back('\0');
    BackingWrite(fd_, line.data(), line.size()).status().IgnoreError();
  }

 private:
  const FileDescriptor &fd_;
};

// The expectations the daemon's body failed, as ERROR lines: the daemon is a
// process of its own that exits, so its failures reach the test only through
// the lines it logs (the parts a failure left are those gtest recorded in
// this process, from before the fork on).
void ReportFailuresOfTheBody() {
  const ::testing::TestResult *result =
      ::testing::UnitTest::GetInstance()->current_test_info()->result();
  for (int i = 0; i < result->total_part_count(); ++i) {
    const ::testing::TestPartResult &part = result->GetTestPartResult(i);
    if (part.failed()) LOG(ERROR) << "the daemon's body failed: " << part;
  }
}

// A mount that is attached nowhere, as the daemon's.
FileDescriptor DetachedMount() {
  absl::StatusOr<FileDescriptor> mount = MountDetached("tmpfs", 0);
  EXPECT_TRUE(mount.ok()) << mount.status();
  return *std::move(mount);
}

// ForkDaemon, for a mount point at `path`.
absl::StatusOr<StartupReporter> ForkDaemonAt(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor held,
                   BackingOpenat(DirFd::kCwd, path, O_PATH));
  MountPoint at = {.directory = std::move(held), .path = path};
  return ForkDaemon(at);
}

struct WrapperRun {
  int exit_status = -1;
  // The wrapper attached a mount at its mount point (gone again).
  bool mounted = false;
  std::vector<std::string> errors;
};

// Runs the wrapper, a process of its own because ForkDaemon exits in it: it
// forks a daemon running `body` with its reporter, which then exits with
// `child_exit`. `fault` fails a call of the wrapper's process. Returns the
// wrapper's exit status and the ERROR lines it logged.
WrapperRun RunWrapper(absl::FunctionRef<void(StartupReporter &)> body,
                      int child_exit = 0,
                      WrapperFault fault = WrapperFault::kNone,
                      bool say_waits = false) {
  // An exit status that ForkDaemonAt gives to nothing.
  constexpr int kNotForked = 111;
  // What one read takes; a longer text takes more reads.
  constexpr size_t kReadSize = 512;
  auto channel = syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  EXPECT_TRUE(channel.ok()) << channel.status();
  auto &[read_end, write_end] = *channel;
  absl::StatusOr<std::string> at = MakeTempDirectory("/tmp", "at");
  EXPECT_TRUE(at.ok()) << at.status();
  absl::StatusOr<pid_t> wrapper = syscalls::fork();
  EXPECT_TRUE(wrapper.ok()) << wrapper.status();
  if (*wrapper == 0) {
    EXPECT_TRUE(read_end.Close().ok());
    ErrorLinesTo errors(write_end);
    g_read_fails = fault == WrapperFault::kRead;
    g_waitpid_fails = fault == WrapperFault::kWaitpid;
    g_waits_are_said = say_waits;
    // Returns in the daemon only.
    absl::StatusOr<StartupReporter> forked = ForkDaemonAt(*at);
    if (!forked.ok()) syscalls::_exit(kNotForked);
    g_read_fails = false;
    g_waitpid_fails = false;
    body(*forked);
    ReportFailuresOfTheBody();
    syscalls::_exit(child_exit);
  }
  EXPECT_TRUE(write_end.Close().ok());
  WrapperRun run;
  std::string text;
  char buf[kReadSize];
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(read_end, buf, sizeof(buf));
    if (!n.ok() || *n == 0) break;
    text.append(buf, *n);
  }
  int wait_status = 0;
  EXPECT_TRUE(syscalls::waitpid(*wrapper, &wait_status, 0).ok());
  EXPECT_TRUE(WIFEXITED(wait_status)) << "wait status " << wait_status;
  run.exit_status = WEXITSTATUS(wait_status);
  run.errors = absl::StrSplit(text, '\0', absl::SkipEmpty());
  run.mounted = BackingUmount2(*at, 0).ok();
  return run;
}

TEST(ForkDaemonTest, ReadyMakesTheWrapperAttachTheMountAndExitZero) {
  const WrapperRun run = RunWrapper(
      [](StartupReporter &r) { EXPECT_TRUE(r.Ready(DetachedMount()).ok()); });
  EXPECT_EQ(run.exit_status, 0);
  EXPECT_THAT(run.errors, testing::IsEmpty());
  EXPECT_TRUE(run.mounted);
}

// The wrapper says at which mount point, and waits for the daemon's exit, so
// that the cache is free once it returns
// (StartupWindowTest.AnAttachThatFailsIsReportedAndLeavesTheCacheFree).
TEST(ForkDaemonTest, AnAttachThatFailsIsPrinted) {
  WrapperRun run = RunWrapper(
      [](StartupReporter &r) {
        absl::StatusOr<FileDescriptor> no_mount =
            BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
        EXPECT_TRUE(no_mount.ok());
        EXPECT_TRUE(r.Ready(*std::move(no_mount)).ok());
      },
      /*child_exit=*/0, WrapperFault::kNone, /*say_waits=*/true);
  EXPECT_EQ(run.exit_status, kMountExitFailure);
  EXPECT_THAT(run.errors, ElementsAre(HasSubstr("attaching the mount at "),
                                      HasSubstr(kWaited)));
  EXPECT_FALSE(run.mounted);
}

TEST(ForkDaemonTest, AFailureIsPrintedAndItsStatusReturned) {
  const WrapperRun run = RunWrapper([](StartupReporter &r) {
    r.Fail(NativeMountError(kMountExitFailure, "mount: nothing here"));
  });
  EXPECT_EQ(run.exit_status, kMountExitFailure);
  EXPECT_THAT(run.errors, ElementsAre(HasSubstr("mount: nothing here")));
}

// The daemon's own log is the child's copy of the wrapper's sink, so its
// lines come back in the same list.
TEST(ForkDaemonTest, AShortSendOfTheReportIsSentOnToTheEnd) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_send_fault = SendFault::kShort;
    r.Fail(NativeMountError(kMountExitFailure, "mount: nothing here"));
  });
  EXPECT_EQ(run.exit_status, kMountExitFailure);
  EXPECT_THAT(run.errors, ElementsAre(HasSubstr("mount: nothing here")));
}

// The daemon is told by the status: it ends when it is not (exit 5 here), as
// main.cc's SetOnInit callback ends the loop.
TEST(ForkDaemonTest, AFailedSendOfReadyIsReturnedToTheDaemon) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_send_fault = SendFault::kFails;
    constexpr int kNotTold = 5;
    if (!r.Ready(DetachedMount()).ok()) syscalls::_exit(kNotTold);
  });
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("before it was ready"),
                                            HasSubstr("exit status 5"))));
}

// The send that a close of the wrapper's end met while it waited for room
// answers ECONNRESET: gone too.
TEST(ForkDaemonTest, AnEconnresetOfTheSendIsAWrapperThatIsGone) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_send_fault = SendFault::kReset;
    EXPECT_TRUE(r.Ready(DetachedMount()).ok());
  });
  EXPECT_THAT(run.errors,
              ElementsAre(HasSubstr("dcfs exited before it was ready")));
}

TEST(ForkDaemonTest, AFailedSendOfAFailureLogsTheFailureAndTheSendError) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_send_fault = SendFault::kFails;
    r.Fail(NativeMountError(kMountExitFailure, "mount: nothing here"));
  });
  EXPECT_THAT(run.errors,
              UnorderedElementsAre(AllOf(HasSubstr("Could not tell"),
                                         HasSubstr("mount: nothing here"),
                                         HasSubstr("Bad file descriptor")),
                                   HasSubstr("before it was ready")));
}

TEST(ForkDaemonTest, AFailedSendOfAWarningIsLoggedAndTheReportGoesOn) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_send_fault = SendFault::kFails;
    r.Warn("the daemon's log is lost");
    g_send_fault = SendFault::kNone;
    EXPECT_TRUE(r.Ready(DetachedMount()).ok());
  });
  EXPECT_EQ(run.exit_status, 0);
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("warning"),
                                            HasSubstr("Bad file descriptor"))));
}

TEST(ForkDaemonTest, AFailedCloseOfTheChannelIsLoggedByTheDaemon) {
  WrapperRun run = RunWrapper([](StartupReporter &r) {
    g_close_fails = true;
    EXPECT_TRUE(r.Ready(DetachedMount()).ok());
  });
  EXPECT_EQ(run.exit_status, 0);
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("close"),
                                            HasSubstr("Bad file descriptor"))));
}

TEST(ForkDaemonTest, ADaemonThatDiesSilentlyIsReportedWithHow) {
  const WrapperRun run = RunWrapper([](StartupReporter &) {}, /*child_exit=*/7);
  EXPECT_EQ(run.exit_status, 32);
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("before it was ready"),
                                            HasSubstr("exit status 7"))));
}

TEST(ForkDaemonTest, ADaemonKilledBeforeItReportsIsReportedWithTheSignal) {
  WrapperRun run = RunWrapper([](StartupReporter &) {
    EXPECT_TRUE(syscalls::kill(syscalls::getpid(), SIGKILL).ok());
  });
  EXPECT_EQ(run.exit_status, 32);
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("before it was ready"),
                                            HasSubstr("killed by signal 9"))));
}

TEST(ForkDaemonTest, ADaemonThatCannotDetachReportsWhy) {
  g_setsid_fails = true;
  constexpr int kDaemonRan = 99;
  const WrapperRun run =
      RunWrapper([](StartupReporter &) { syscalls::_exit(kDaemonRan); });
  g_setsid_fails = false;
  EXPECT_NE(run.exit_status, 0);
  EXPECT_THAT(run.errors, ElementsAre(HasSubstr("setsid")));
}

// A read of the channel that fails is no report: it is not said how the daemon
// ended.
TEST(ForkDaemonTest, AFailedReadOfTheReportIsReportedAsSuch) {
  WrapperRun run = RunWrapper(
      [](StartupReporter &r) { EXPECT_TRUE(r.Ready(DetachedMount()).ok()); },
      /*child_exit=*/0, WrapperFault::kRead, /*say_waits=*/true);
  EXPECT_EQ(run.exit_status, kMountExitFailure);
  EXPECT_THAT(run.errors,
              ElementsAre(AllOf(HasSubstr("Could not read the startup report"),
                                HasSubstr("recvmsg"),
                                Not(HasSubstr("before it was ready"))),
                          HasSubstr(kWaited)));
}

// A wait that fails (ECHILD: whoever ran the wrapper ignores SIGCHLD, so the
// daemon was reaped already) says so in place of how the daemon ended.
TEST(ForkDaemonTest, AFailedWaitForASilentDaemonSaysHowIsUnknown) {
  WrapperRun run = RunWrapper([](StartupReporter &) {},
                              /*child_exit=*/0, WrapperFault::kWaitpid);
  EXPECT_EQ(run.exit_status, kMountExitFailure);
  EXPECT_THAT(run.errors, ElementsAre(AllOf(HasSubstr("before it was ready"),
                                            HasSubstr("how is unknown"),
                                            HasSubstr("waitpid("))));
}

}  // namespace
}  // namespace dcfs

extern "C" pid_t __wrap_setsid() {
  if (dcfs::g_setsid_fails) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "setsid"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return dcfs::Fails(EPERM);
  }
  return __real_setsid();
}

extern "C" ssize_t __wrap_recvmsg(int fd, struct msghdr *absl_nonnull message,
                                  int flags) {
  if (dcfs::g_read_fails) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "recvmsg"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return dcfs::Fails(EIO);
  }
  return __real_recvmsg(fd, message, flags);
}

extern "C" pid_t __wrap_waitpid(pid_t pid, int *wstatus, int options) {
  if (dcfs::g_waitpid_fails) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "waitpid"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return dcfs::Fails(ECHILD);
  }
  pid_t waited = __real_waitpid(pid, wstatus, options);
  if (dcfs::g_waits_are_said) LOG(ERROR) << dcfs::kWaited;
  return waited;
}

extern "C" ssize_t __wrap_sendmsg(int fd,
                                  const struct msghdr *absl_nonnull message,
                                  int flags) {
  if (dcfs::g_send_fault != dcfs::SendFault::kNone) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sendmsg"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    if (dcfs::g_send_fault == dcfs::SendFault::kFails) {
      return __real_sendmsg(-1, message, flags);  // EBADF
    }
    if (dcfs::g_send_fault == dcfs::SendFault::kReset) {
      dcfs::g_send_fault = dcfs::SendFault::kNone;
      return dcfs::Fails(ECONNRESET);
    }
    dcfs::g_send_fault = dcfs::SendFault::kNone;
    struct iovec first = {.iov_base = message->msg_iov->iov_base, .iov_len = 1};
    struct msghdr shorter = *message;
    shorter.msg_iov = &first;
    return __real_sendmsg(fd, &shorter, flags);
  }
  return __real_sendmsg(fd, message, flags);
}

extern "C" int __wrap_close(int fd) {
  if (dcfs::g_close_fails) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "close"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    dcfs::g_close_fails = false;
    __real_close(fd);
    return __real_close(fd);  // EBADF
  }
  return __real_close(fd);
}
