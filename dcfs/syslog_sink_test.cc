// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syslog_sink.h"

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/socket.h>
#include <sys/statfs.h>
#include <sys/syslog.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>  // IWYU pragma: keep (STDERR_FILENO)

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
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

namespace {

// The errno the next socket(2) fails with (0: none).
int g_socket_error = 0;
// The errno the next fstatfs(2) fails with (0: none).
int g_fstatfs_error = 0;

// What a call that fails with `error` returns.
int FailWith(int error) {
  errno = error;
  return -1;
}

}  // namespace

extern "C" {
int __real_socket(int domain, int type, int protocol);
// The prototype of the function the linker's --wrap calls instead.
decltype(__real_socket) __wrap_socket;
int __wrap_socket(int domain, int type, int protocol) {
  if (int error = std::exchange(g_socket_error, 0); error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "socket"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return FailWith(error);
  }
  return __real_socket(domain, type, protocol);
}

int __real_fstatfs64(int fd, struct statfs *absl_nonnull buf);
decltype(__real_fstatfs64) __wrap_fstatfs64;
int __wrap_fstatfs64(int fd, struct statfs *absl_nonnull buf) {
  if (int error = std::exchange(g_fstatfs_error, 0); error != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fstatfs64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return FailWith(error);
  }
  return __real_fstatfs64(fd, buf);
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

TEST(SyslogPriorityTest, EachSeverityHasItsOwnPriority) {
  EXPECT_EQ(SyslogPriority(absl::LogSeverity::kInfo), LOG_INFO);
  EXPECT_EQ(SyslogPriority(absl::LogSeverity::kWarning), LOG_WARNING);
  EXPECT_EQ(SyslogPriority(absl::LogSeverity::kError), LOG_ERR);
  EXPECT_EQ(SyslogPriority(absl::LogSeverity::kFatal), LOG_CRIT);
}

// A severity of a later Abseil's, which this one has no name for.
TEST(SyslogPriorityTest, ASeverityWithoutANameIsAnError) {
  constexpr int kPastFatal = static_cast<int>(absl::LogSeverity::kFatal) + 1;
  EXPECT_EQ(SyslogPriority(static_cast<absl::LogSeverity>(kPastFatal)),
            LOG_ERR);
}

// The one knob (stderrthreshold) decides what reaches syslog.
TEST(SyslogThresholdTest, OnlyMessagesAtOrAboveTheThresholdAreSent) {
  EXPECT_FALSE(SyslogSink::Wants(absl::LogSeverityAtLeast::kWarning,
                                 absl::LogSeverity::kInfo));
  EXPECT_TRUE(SyslogSink::Wants(absl::LogSeverityAtLeast::kWarning,
                                absl::LogSeverity::kWarning));
  EXPECT_TRUE(SyslogSink::Wants(absl::LogSeverityAtLeast::kWarning,
                                absl::LogSeverity::kError));
  EXPECT_TRUE(SyslogSink::Wants(absl::LogSeverityAtLeast::kInfo,
                                absl::LogSeverity::kInfo));
  EXPECT_FALSE(SyslogSink::Wants(absl::LogSeverityAtLeast::kError,
                                 absl::LogSeverity::kWarning));
  EXPECT_FALSE(SyslogSink::Wants(absl::LogSeverityAtLeast::kInfinity,
                                 absl::LogSeverity::kFatal));
}

TEST(SyslogFormatTest, APriorityTheIdentityAndThePidThenTheMessage) {
  EXPECT_EQ(SyslogSink::Format(absl::LogSeverity::kWarning, 42, "a % b"),
            "<28>dcfs[42]: a % b");
  EXPECT_EQ(SyslogSink::Format(absl::LogSeverity::kInfo, 7, ""),
            "<30>dcfs[7]: ");
}

// A logger: a datagram socket bound at `path`, as syslogd's /dev/log, whose
// reads do not block.
absl::StatusOr<FileDescriptor> BindLogger(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0));
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  path.copy(address.sun_path, sizeof(address.sun_path) - 1);
  RETURN_IF_ERROR(syscalls::bind(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return fd;
}

// The next datagram the logger has, or EAGAIN's status if none.
absl::StatusOr<std::string> Received(const FileDescriptor &logger) {
  constexpr size_t kLongest = 4096;  // longer than any line the tests log
  std::array<char, kLongest> buf{};
  ASSIGN_OR_RETURN(size_t n, BackingRead(logger, buf.data(), buf.size()));
  return std::string(buf.data(), n);
}

// A short directory for the sockets (sun_path holds 107 bytes).
std::string SocketDir() {
  absl::StatusOr<std::string> dir = syscalls::mkdtemp("/tmp/syslog-XXXXXX");
  EXPECT_THAT(dir, IsOk());
  return dir.value_or("/tmp");
}

// Each line at or above the threshold is one datagram to the logger the sink
// connected to when it was made; a line below it is not sent.
TEST(SyslogSinkTest, EachLineIsOneDatagramToTheLogger) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_THAT(sink.unreachable(), IsOk());
  absl::AddLogSink(&sink);
  LOG(INFO) << "below the threshold";
  LOG(WARNING) << "first";
  LOG(ERROR) << "second";
  absl::RemoveLogSink(&sink);
  pid_t pid = syscalls::getpid();
  EXPECT_THAT(Received(logger), absl_testing::IsOkAndHolds(absl::StrCat(
                                    "<28>dcfs[", pid, "]: first")));
  EXPECT_THAT(Received(logger), absl_testing::IsOkAndHolds(absl::StrCat(
                                    "<27>dcfs[", pid, "]: second")));
  EXPECT_EQ(StatusToErrno(Received(logger).status()), EAGAIN);
}

// What `logger` got for the line `line` after one line was lost to a logger
// that was gone: the notice of the lost one, then the line.
void ExpectNoticeOfOneThenLine(const FileDescriptor &logger,
                               std::string_view line) {
  EXPECT_THAT(
      Received(logger),
      absl_testing::IsOkAndHolds(testing::AllOf(
          testing::StartsWith(absl::StrCat("<", LOG_DAEMON | LOG_WARNING, ">")),
          testing::HasSubstr("1 log line was lost, the last failure: "))));
  EXPECT_THAT(
      Received(logger),
      absl_testing::IsOkAndHolds(testing::EndsWith(absl::StrCat("]: ", line))));
  EXPECT_EQ(StatusToErrno(Received(logger).status()), EAGAIN);
}

// A logger that restarts closes its socket, removes the name and binds a new
// socket there (rsyslog, busybox syslogd). The next line reaches the new one,
// itself and not only the lines after it, restart after restart; a line sent
// while no logger is there is lost, and told.
TEST(SyslogSinkTest, ALoggerThatRestartsGetsTheNextLine) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  absl::AddLogSink(&sink);
  absl::Cleanup remove_sink = [&sink] { absl::RemoveLogSink(&sink); };
  for (int restart = 0; restart < 2; ++restart) {
    logger = absl::UnavailableError("closed");
    ASSERT_THAT(syscalls::unlink(path), IsOk());
    logger = BindLogger(path);
    ASSERT_THAT(logger, IsOk());
    LOG(WARNING) << "next " << restart;
    EXPECT_THAT(Received(*logger), absl_testing::IsOkAndHolds(testing::EndsWith(
                                       absl::StrCat("]: next ", restart))));
    EXPECT_EQ(StatusToErrno(Received(*logger).status()), EAGAIN);
  }
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  LOG(WARNING) << "lost: no logger";
  logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  LOG(WARNING) << "after";
  ExpectNoticeOfOneThenLine(*logger, "after");
}

// /dev/log is a symbolic link where systemd is: the new socket is looked for
// where the link led when the sink was made.
TEST(SyslogSinkTest, ALoggerBehindALinkGetsTheNextLineAfterItsRestart) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  std::string link = absl::StrCat(SocketDir(), "/link");
  ASSERT_THAT(syscalls::symlink(path, link), IsOk());
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, link);
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  absl::AddLogSink(&sink);
  LOG(WARNING) << "next";
  absl::RemoveLogSink(&sink);
  EXPECT_THAT(Received(*logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: next")));
}

// Only a socket in the held directory itself is connected to again: a
// symbolic link that took the name leads anywhere, dcfs's own mount included,
// and is not followed.
TEST(SyslogSinkTest, ALinkThatTookTheLoggersNameIsNotFollowed) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  std::string elsewhere = absl::StrCat(SocketDir(), "/log");
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor other, BindLogger(elsewhere));
  ASSERT_THAT(syscalls::symlink(elsewhere, path), IsOk());
  absl::AddLogSink(&sink);
  LOG(WARNING) << "lost";
  absl::RemoveLogSink(&sink);
  EXPECT_EQ(StatusToErrno(Received(other).status()), EAGAIN);
}

// A directory that is not on tmpfs could make the lookup wait (for a disk, or
// for dcfs itself), so a logger there is not connected to again.
TEST(SyslogSinkTest, ALoggerOffTmpfsIsNotConnectedToAgain) {
  std::string dir = SocketDir();
  ASSERT_THAT(BackingMount("ramfs", dir, "ramfs", 0, ""), IsOk());
  absl::Cleanup unmount = [&dir] {
    EXPECT_THAT(BackingUmount2(dir, MNT_DETACH), IsOk());
  };
  std::string path = absl::StrCat(dir, "/log");
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_THAT(sink.unreachable(), IsOk());
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  absl::AddLogSink(&sink);
  LOG(WARNING) << "lost";
  absl::RemoveLogSink(&sink);
  EXPECT_EQ(StatusToErrno(Received(*logger).status()), EAGAIN);
}

// The same when what the directory is on cannot be told: the logger there at
// the start gets the lines, and one that restarts is not connected to again.
TEST(SyslogSinkTest, ALoggerWhoseFileSystemIsUnknownIsNotConnectedToAgain) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  g_fstatfs_error = EIO;
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_THAT(sink.unreachable(), IsOk());
  absl::AddLogSink(&sink);
  absl::Cleanup remove_sink = [&sink] { absl::RemoveLogSink(&sink); };
  LOG(WARNING) << "first";
  EXPECT_THAT(Received(*logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: first")));
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  LOG(WARNING) << "lost";
  EXPECT_EQ(StatusToErrno(Received(*logger).status()), EAGAIN);
}

// A logger that never reads: once its queue is full (net.unix.max_dgram_qlen
// datagrams, shared by every process that logs to it) a line is lost and the
// call returns, on the daemon's only serving thread, instead of waiting for
// the logger. Logging more lines than the queue holds ends; a blocking send
// would wait here for ever.
TEST(SyslogSinkTest, AFullLoggerLosesLinesInsteadOfWaiting) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  ASSERT_OK_AND_ASSIGN(std::string queue_length,
                       ReadFileToString("/proc/sys/net/unix/max_dgram_qlen"));
  int queued = 0;
  ASSERT_TRUE(
      absl::SimpleAtoi(absl::StripAsciiWhitespace(queue_length), &queued))
      << queue_length;
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  absl::AddLogSink(&sink);
  // Twice the queue and more: the kernel queues one past max_dgram_qlen.
  int lines = (2 * queued) + 2;
  for (int i = 0; i < lines; ++i) LOG(WARNING) << "line " << i;
  absl::RemoveLogSink(&sink);
  // The first lines are there; the queue holds fewer than were logged.
  EXPECT_THAT(Received(logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: line 0")));
  int received = 1;
  while (Received(logger).ok()) ++received;
  EXPECT_LT(received, lines);
}

// The lines a full logger lost are told by the next line that is sent: one
// datagram at WARNING first, with the number lost and the last failure by
// errno and text, whatever the threshold (here ERROR), and then the line. The
// number is the lost lines the sink wanted: the INFO lines below the
// threshold are not in it.
TEST(SyslogSinkTest, TheLinesAFullLoggerLostAreToldBeforeTheNextOne) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  ASSERT_OK_AND_ASSIGN(std::string queue_length,
                       ReadFileToString("/proc/sys/net/unix/max_dgram_qlen"));
  int queued = 0;
  ASSERT_TRUE(
      absl::SimpleAtoi(absl::StripAsciiWhitespace(queue_length), &queued))
      << queue_length;
  SyslogSink sink(absl::LogSeverityAtLeast::kError, path);
  absl::AddLogSink(&sink);
  int lines = (2 * queued) + 2;
  for (int i = 0; i < lines; ++i) {
    LOG(ERROR) << "line " << i;
    LOG(INFO) << "below the threshold " << i;
  }
  int received = 0;
  while (Received(logger).ok()) ++received;
  ASSERT_LT(received, lines);
  LOG(ERROR) << "after";
  absl::RemoveLogSink(&sink);
  EXPECT_THAT(
      Received(logger),
      absl_testing::IsOkAndHolds(testing::AllOf(
          testing::StartsWith(absl::StrCat("<", LOG_DAEMON | LOG_WARNING, ">")),
          testing::HasSubstr(absl::StrCat(lines - received,
                                          " log lines were "
                                          "lost, the last failure: ")),
          testing::HasSubstr("EAGAIN"))));
  EXPECT_THAT(Received(logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: after")));
  EXPECT_EQ(StatusToErrno(Received(logger).status()), EAGAIN);
}

// A logger not there when the sink is made gets the lines from its start on,
// after a notice of those before it.
TEST(SyslogSinkTest, ALoggerThatStartsLaterGetsTheNextLine) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_THAT(
      sink.unreachable(),
      absl_testing::StatusIs(testing::_, testing::HasSubstr("connecting to the "
                                                            "syslog socket")));
  absl::AddLogSink(&sink);
  absl::Cleanup remove_sink = [&sink] { absl::RemoveLogSink(&sink); };
  LOG(WARNING) << "lost";
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  LOG(WARNING) << "first";
  ExpectNoticeOfOneThenLine(logger, "first");
}

// A name too long for an AF_UNIX address, or no socket to connect (out of
// descriptors), loses every line.
TEST(SyslogSinkTest, NoSocketAtTheStartLosesEveryLine) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  SyslogSink too_long(absl::LogSeverityAtLeast::kWarning,
                      std::string(sizeof(sockaddr_un::sun_path), 'x'));
  EXPECT_THAT(too_long.unreachable(),
              absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  g_socket_error = EMFILE;
  SyslogSink no_socket(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_EQ(StatusToErrno(no_socket.unreachable()), EMFILE);
  absl::AddLogSink(&no_socket);
  absl::AddLogSink(&too_long);
  LOG(WARNING) << "lost";
  absl::RemoveLogSink(&too_long);
  absl::RemoveLogSink(&no_socket);
  EXPECT_EQ(StatusToErrno(Received(logger).status()), EAGAIN);
}

// The test's standard error, kept, and put back when this ends.
class KeptStandardError {
 public:
  KeptStandardError() : kept_(syscalls::dup(standard_error_.get())) {
    EXPECT_THAT(kept_, IsOk());
  }
  KeptStandardError(const KeptStandardError &) = delete;
  KeptStandardError &operator=(const KeptStandardError &) = delete;
  KeptStandardError(KeptStandardError &&) = delete;
  KeptStandardError &operator=(KeptStandardError &&) = delete;
  ~KeptStandardError() {
    if (kept_.ok()) EXPECT_THAT(syscalls::dup2(*kept_, STDERR_FILENO), IsOk());
  }

  // Descriptor 2, whatever it is now.
  const FileDescriptor &get() const { return standard_error_.get(); }

  // One write(2) of `text` to it, as glibc or a crash handler makes.
  absl::Status Write(std::string_view text) const {
    return BackingWrite(get(), text.data(), text.size()).status();
  }

 private:
  BorrowedFd standard_error_{STDERR_FILENO};
  absl::StatusOr<FileDescriptor> kept_;
};

// What is written to descriptor 2 is a datagram to the logger, as it is, and
// the write does not wait for a full logger: the daemon serves on the thread
// that writes. The flag is looked at before the queue is filled, so that a
// blocking descriptor fails here instead of waiting without end below.
// No proof, and none was tried: that dup2(2) makes a number name the socket,
// and the wait, are the kernel's behaviour.
TEST(SyslogSinkTest, StandardErrorIsTheLoggersSocketAndDoesNotWait) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  ASSERT_OK_AND_ASSIGN(std::string queue_length,
                       ReadFileToString("/proc/sys/net/unix/max_dgram_qlen"));
  int queued = 0;
  ASSERT_TRUE(
      absl::SimpleAtoi(absl::StripAsciiWhitespace(queue_length), &queued))
      << queue_length;
  KeptStandardError standard_error;
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path,
                  SyslogSink::StandardError::kToLogger);
  EXPECT_THAT(sink.unreachable(), IsOk());
  ASSERT_THAT(standard_error.Write("free(): invalid pointer\n"), IsOk());
  EXPECT_THAT(Received(logger),
              absl_testing::IsOkAndHolds("free(): invalid pointer\n"));
  ASSERT_OK_AND_ASSIGN(int flags,
                       syscalls::fcntl<F_GETFL>(standard_error.get()));
  ASSERT_NE(flags & O_NONBLOCK, 0);
  absl::Status written = absl::OkStatus();
  for (int i = 0; written.ok() && i <= 2 * queued; ++i) {
    written = standard_error.Write("line\n");
  }
  EXPECT_EQ(StatusToErrno(written), EAGAIN);
}

// With no logger descriptor 2 is left as it is (the daemon's: /dev/null). It
// becomes the socket when the sink first reaches a logger, and follows the
// sink to one that restarted, once a line of the sink's found the old one
// gone.
// No proof, and none was tried: that both numbers name one socket is the
// kernel's behaviour.
TEST(SyslogSinkTest, StandardErrorFollowsTheSinkToALogger) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  KeptStandardError standard_error;
  ASSERT_OK_AND_ASSIGN(FileDescriptor null,
                       BackingOpenat(DirFd::kCwd, "/dev/null", O_WRONLY));
  ASSERT_THAT(syscalls::dup2(null, STDERR_FILENO), IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path,
                  SyslogSink::StandardError::kToLogger);
  EXPECT_THAT(standard_error.Write("into /dev/null"), IsOk());
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  absl::AddLogSink(&sink);
  absl::Cleanup remove_sink = [&sink] { absl::RemoveLogSink(&sink); };
  LOG(WARNING) << "first";
  EXPECT_THAT(Received(*logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: first")));
  ASSERT_THAT(standard_error.Write("raw"), IsOk());
  EXPECT_THAT(Received(*logger), absl_testing::IsOkAndHolds("raw"));
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  LOG(WARNING) << "next";
  EXPECT_THAT(Received(*logger),
              absl_testing::IsOkAndHolds(testing::EndsWith("]: next")));
  ASSERT_THAT(standard_error.Write("raw again"), IsOk());
  EXPECT_THAT(Received(*logger), absl_testing::IsOkAndHolds("raw again"));
}

}  // namespace
}  // namespace dcfs
