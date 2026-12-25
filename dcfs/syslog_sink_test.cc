// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/syslog_sink.h"

#include <sys/socket.h>
#include <sys/syslog.h>
#include <sys/types.h>
#include <sys/un.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/log/log.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The errno the next socket(2) fails with (0: none).
int g_socket_error = 0;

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
    errno = error;
    return -1;
  }
  return __real_socket(domain, type, protocol);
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

// The one knob (dcfs.stderrthreshold) decides what reaches syslog.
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

// A logger that goes away loses the lines sent while it is gone, and one bound
// again at the name gets nothing: the sink never connects by path again.
TEST(SyslogSinkTest, ALoggerThatWentAwayIsNeverReachedByPathAgain) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  absl::StatusOr<FileDescriptor> logger = BindLogger(path);
  ASSERT_THAT(logger, IsOk());
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  logger = absl::UnavailableError("closed");
  ASSERT_THAT(syscalls::unlink(path), IsOk());
  absl::AddLogSink(&sink);
  LOG(WARNING) << "lost: no logger";
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, BindLogger(path));
  LOG(WARNING) << "lost: not connected again";
  absl::RemoveLogSink(&sink);
  EXPECT_EQ(StatusToErrno(Received(again).status()), EAGAIN);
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

// A logger not there when the sink is made, or a name too long for an
// AF_UNIX address, loses every line.
TEST(SyslogSinkTest, NoLoggerAtTheStartLosesEveryLine) {
  std::string path = absl::StrCat(SocketDir(), "/log");
  SyslogSink sink(absl::LogSeverityAtLeast::kWarning, path);
  SyslogSink too_long(absl::LogSeverityAtLeast::kWarning,
                      std::string(sizeof(sockaddr_un::sun_path), 'x'));
  EXPECT_THAT(
      sink.unreachable(),
      absl_testing::StatusIs(testing::_, testing::HasSubstr("connecting to the "
                                                            "syslog socket")));
  EXPECT_THAT(too_long.unreachable(),
              absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  // No socket to connect (out of descriptors): the same.
  g_socket_error = EMFILE;
  SyslogSink no_socket(absl::LogSeverityAtLeast::kWarning, path);
  EXPECT_EQ(StatusToErrno(no_socket.unreachable()), EMFILE);
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger(path));
  absl::AddLogSink(&sink);
  absl::AddLogSink(&too_long);
  LOG(WARNING) << "lost";
  absl::RemoveLogSink(&too_long);
  absl::RemoveLogSink(&sink);
  EXPECT_EQ(StatusToErrno(Received(logger).status()), EAGAIN);
}

}  // namespace
}  // namespace dcfs
