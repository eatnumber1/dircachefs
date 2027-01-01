// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
// No proof: the tests are of code that goes, moved as they were. None tried.
// Regression test for 0795d12: FuseRequest::Reply*() helpers must build
// their failure Status via bedrock::ErrnoToStatus() (which attaches the
// kErrnoTypeUrl payload GetErrnoFromStatus() needs to recover the original
// errno), not absl::ErrnoToStatus() (which carries no payload) -- so a
// caller that needs to know *why* sending a reply failed (e.g. a broken
// FUSE channel) can actually recover the specific errno from the returned
// Status, rather than just an opaque failure.
//
// A GETATTR decoded as SessionLoop decodes it is served by a FuseRequest
// whose device (a fake ReplySink) fails the reply's write with a chosen
// errno: deterministic fault injection with no real kernel or mountpoint
// involved.

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/fuse.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;

// State the test's fake device and handler share.
struct FakeChannel {
  // Set by the handler below once FuseRequest::ReplyErrno() returns.
  std::optional<absl::Status> reply_status;
  // The errno the *next* write should fail with (0 means: succeed).
  int next_writev_errno = 0;
  // If set, FakeGetattr replies with ReplyFailureAndLogIfNotOk(*fail_with),
  // the way fuse_dispatch.cc's Serve() does, instead of ReplyErrno(ENOENT).
  std::optional<absl::Status> fail_with;
  // If set, FakeGetattr sends a success reply (which the channel fails with
  // next_writev_errno) and hands its status to ReplyFailureAndLogIfNotOk.
  bool reply_attr_then_fail = false;
  // The errno the GETATTR reply's writev() fails with (the default: EIO, a
  // broken channel, or none when fail_with is set, whose reply is sent).
  std::optional<int> getattr_writev_errno;
  // The status the success reply of reply_attr_then_fail returned.
  std::optional<absl::Status> sent_status;
  // How many times the request wrote to the device: each reply to the
  // GETATTR.
  int writev_calls = 0;
};

// The device's side of the replies: each write counted, and failed with
// the channel's next_writev_errno when it is set, as the kernel's write
// fails.
class FakeDevice final : public ReplySink {
 public:
  explicit FakeDevice(FakeChannel &channel) : channel_(channel) {}
  absl::Status Write(std::span<const struct iovec> /*parts*/) override {
    ++channel_.writev_calls;
    if (channel_.next_writev_errno != 0) {
      return ErrnoToStatus(channel_.next_writev_errno, "writev");
    }
    return absl::OkStatus();
  }

 private:
  FakeChannel &channel_;
};

// The handler under test: wraps the request in a real dcfs::FuseRequest,
// exactly as fuse_dispatch.cc's Serve does, and calls ReplyErrno() -- one
// representative of every Reply* method, which all write through the same
// FuseRequest::Send.
void FakeGetattr(FakeChannel *absl_nonnull channel, FuseRequest &fr) {
  if (channel->reply_attr_then_fail) {
    struct stat st = {};
    absl::Status sent = fr.ReplyAttr(st, absl::Seconds(1));
    channel->sent_status = sent;
    fr.ReplyFailureAndLogIfNotOk(sent);
    channel->reply_status = absl::OkStatus();
    return;
  }
  if (channel->fail_with.has_value()) {
    fr.ReplyFailureAndLogIfNotOk(*channel->fail_with);
    channel->reply_status = absl::OkStatus();
    return;
  }
  channel->reply_status = fr.ReplyErrno(ENOENT);
}

// Serves one GETATTR with FakeGetattr, its reply's write (the only write)
// failing with the chosen errno (EIO, a broken channel, by default).
void RunGetattr(FakeChannel &channel) {
  channel.next_writev_errno = channel.getattr_writev_errno.value_or(
      channel.fail_with.has_value() ? 0 : EIO);
  // chosen: a unique; the root, which FakeGetattr ignores.
  constexpr uint64_t kUnique = 2;
  DecodedRequest request = {
      .header = {.opcode = FUSE_GETATTR, .unique = kUnique, .nodeid = 1},
      .body = GetattrRequest{}};
  FakeDevice device(channel);
  FuseRequest fr(device, request);
  FakeGetattr(&channel, fr);
}

TEST(FuseRequestChannelTest, ReplyErrnoPreservesWriteFailureErrno) {
  FakeChannel channel;
  RunGetattr(channel);
  ASSERT_TRUE(channel.reply_status.has_value())
      << "FUSE_GETATTR did not reach the .getattr op handler";
  EXPECT_THAT(channel.reply_status,
              testing::Optional(testing::ResultOf("errno", &GetErrnoFromStatus,
                                                  IsOkAndHolds(EIO))));
}

// Collects the log lines at ERROR and above while it lives.
class ErrorCapture : public absl::LogSink {
 public:
  ErrorCapture() { absl::AddLogSink(this); }
  ErrorCapture(const ErrorCapture &) = delete;
  ErrorCapture &operator=(const ErrorCapture &) = delete;
  ErrorCapture(ErrorCapture &&) = delete;
  ErrorCapture &operator=(ErrorCapture &&) = delete;
  ~ErrorCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// Collects the log lines at WARNING and above while it lives.
class WarningCapture : public absl::LogSink {
 public:
  WarningCapture() { absl::AddLogSink(this); }
  WarningCapture(const WarningCapture &) = delete;
  WarningCapture &operator=(const WarningCapture &) = delete;
  WarningCapture(WarningCapture &&) = delete;
  WarningCapture &operator=(WarningCapture &&) = delete;
  ~WarningCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kWarning) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// docs/style.md 1.7: the handler that replies is the one place that logs a
// request's failure, and an errno the backing filesystem answered with
// (ENOENT from openat) is the answer, not a failure of dcfs.
TEST(FuseRequestChannelTest, ABackingErrnoIsNotLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(ENOENT, "openat(5, \"x\")");
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
}

// A success reply that fails (a broken channel: its write fails with EIO) is a
// failure of dcfs, logged once at ERROR with what failed, and the used request
// is not replied to a second time.
TEST(FuseRequestChannelTest, AFailedSuccessReplyIsLoggedOnceAtError) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines,
              testing::ElementsAre(testing::HasSubstr("(attributes)")))
      << absl::StrJoin(capture.lines, "\n");
}

// A reply the kernel no longer waits for is no failure of dcfs (F605): the
// kernel's write of a reply returns ENOENT when the connection was aborted or
// no request it read has the reply's unique id
// (fs/fuse/dev.c:fuse_dev_do_write, Linux v6.18; libfuse 3.18.2 passed it on
// silently, lib/fuse_lowlevel.c:fuse_write_msg_dev). The reply's status still
// carries ENOENT, is not marked as dcfs's own, and the used request is not
// replied to again (one write).
// Pinned: FuseDeviceFactsTest.AReplyWithNoPendingRequestFailsWithEnoent
TEST(FuseRequestChannelTest,
     AReplyTheKernelNoLongerWaitsForIsNotLoggedAtError) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  channel.getattr_writev_errno = ENOENT;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  absl::Status sent = channel.sent_status.value_or(
      absl::InternalError("the success reply was not sent"));
  EXPECT_THAT(GetErrnoFromStatus(sent), absl_testing::IsOkAndHolds(ENOENT));
  EXPECT_FALSE(ProducedByDcfs(sent));
  EXPECT_EQ(channel.writev_calls, 1);
}

// The same for the reply that carries a failure: an operation fails with the
// backing filesystem's errno (no log line of dcfs's), and the kernel no longer
// waits for the request, so the reply of the errno is not a failure of dcfs
// either (F605; fuse_dispatch.cc's Serve does this for every operation).
TEST(FuseRequestChannelTest, AFailureReplyTheKernelDroppedIsNotLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(EACCES, "openat(5, \"x\")");
  channel.getattr_writev_errno = ENOENT;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::IsEmpty())
      << absl::StrJoin(capture.lines, "\n");
  EXPECT_EQ(channel.writev_calls, 1);
}

// A dropped reply is logged below ERROR, so that the next sighting of F605 has
// something to be caught by: why the kernel no longer waited (an aborted
// connection, a wrong id, a second reply) is not known.
TEST(FuseRequestChannelTest, ADroppedReplyIsLoggedAsAWarningNamingIt) {
  FakeChannel channel;
  channel.reply_attr_then_fail = true;
  channel.getattr_writev_errno = ENOENT;
  WarningCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(capture.lines, testing::ElementsAre(testing::AllOf(
                                 testing::HasSubstr("(attributes)"),
                                 testing::HasSubstr("kernel no longer waits"))))
      << absl::StrJoin(capture.lines, "\n");
}

// Every other errno of a failure reply stays an error of dcfs, logged once.
TEST(FuseRequestChannelTest, AFailureReplyThatFailsOtherwiseIsLoggedAtError) {
  FakeChannel channel;
  channel.fail_with = ErrnoToStatus(EACCES, "openat(5, \"x\")");
  channel.getattr_writev_errno = EIO;
  ErrorCapture capture;
  RunGetattr(channel);
  EXPECT_THAT(
      capture.lines,
      testing::ElementsAre(testing::HasSubstr("Failed to reply with failure")))
      << absl::StrJoin(capture.lines, "\n");
}

}  // namespace
}  // namespace dcfs
