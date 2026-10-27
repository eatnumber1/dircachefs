// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_outbox.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

class FakeTransport : public DeliveryTransport {
 public:
  absl::Status Deliver(const OutboxMessage &message) override {
    delivered_.push_back(message);
    if (!ack_next_) {
      return absl::UnavailableError("receiver not acknowledging");
    }
    return absl::OkStatus();
  }

  void SetAck(bool ack) { ack_next_ = ack; }
  const std::vector<OutboxMessage> &delivered() const { return delivered_; }

 private:
  bool ack_next_ = true;
  std::vector<OutboxMessage> delivered_;
};

class OutboxTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/outbox.XXXXXX"));
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  std::string root_;
};

TEST_F(OutboxTest, EnqueueDurableMessageWithFsyncAndRename) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
  OutboxMessage msg = {.id = "msg1", .route = "Launcher", .body = "hello"};
  EXPECT_THAT(outbox.Enqueue(msg), IsOk());

  EXPECT_TRUE(outbox.IsPending("msg1"));
  ASSERT_OK_AND_ASSIGN(OutboxMessage read, outbox.Read("msg1"));
  EXPECT_EQ(read.id, "msg1");
  EXPECT_EQ(read.route, "Launcher");
  EXPECT_EQ(read.body, "hello");
}

TEST_F(OutboxTest, DeliverErasesMessageOnAcknowledgment) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());

  FakeTransport transport;
  EXPECT_THAT(outbox.Deliver("complete", transport), IsOk());
  EXPECT_FALSE(outbox.IsPending("complete"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> pending, outbox.ListPending());
  EXPECT_THAT(pending, IsEmpty());
}

TEST_F(OutboxTest, DeliveryWithNoAckStaysPending) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());

  FakeTransport transport;
  transport.SetAck(false);
  EXPECT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_TRUE(outbox.IsPending("complete"));
}

TEST_F(OutboxTest, DeadLauncherReportDeliveredAfterRestartAndAcked) {
  {
    ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
    OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
    ASSERT_THAT(outbox.Enqueue(msg), IsOk());

    FakeTransport dead_launcher;
    dead_launcher.SetAck(false);
    EXPECT_THAT(outbox.Deliver("complete", dead_launcher),
                StatusIs(absl::StatusCode::kUnavailable));
  }

  // Same-named foreman restarts: opens same outbox directory.
  {
    ASSERT_OK_AND_ASSIGN(Outbox restarted, Outbox::Open(root_));
    EXPECT_TRUE(restarted.IsPending("complete"));

    FakeTransport recovered_launcher;
    recovered_launcher.SetAck(true);
    EXPECT_THAT(restarted.RedeliverAll(recovered_launcher), IsOk());
    EXPECT_FALSE(restarted.IsPending("complete"));
  }
}

TEST_F(OutboxTest, OneDeathNoticeSentToMain) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
  FakeTransport transport;
  EXPECT_THAT(outbox.SendDeathNoticeToMain("foreman-5", transport), IsOk());

  ASSERT_EQ(transport.delivered().size(), 1);
  EXPECT_EQ(transport.delivered()[0].route, "Main");
  EXPECT_EQ(transport.delivered()[0].id, "death:foreman-5");
  EXPECT_FALSE(outbox.IsPending("death:foreman-5"));
}

TEST_F(OutboxTest, MisroutedReportRejected) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_));
  // A completion report misrouted to Main instead of Launcher must be rejected.
  OutboxMessage misrouted = {.id = "complete", .route = "Main", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(misrouted), IsOk());

  FakeTransport transport;
  EXPECT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_TRUE(outbox.IsPending("complete"));
}

}  // namespace
}  // namespace dcfs::foreman
