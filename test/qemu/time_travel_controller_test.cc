// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the time-travel controller (row F1540) against a scripted
// guest: no UML, no socket. The link is closed when the script runs out,
// which ends Run() with an error.
#include "test/qemu/time_travel_controller.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/time_travel_message.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;

constexpr TimeTravelOp kAck = TimeTravelOp::kAck;
constexpr std::uint64_t kEpoch = 1'700'000'000'000'000'000;
// UM_TIMETRAVEL_SCHEDSHM_VERSION and the header's hdr[4096].
constexpr std::uint32_t kSchedshmVersion = 2;
constexpr std::size_t kSchedshmHeaderBytes = 4096;
// Virtual times, in ns.
constexpr std::uint64_t kEarly = 200;
constexpr std::uint64_t kMiddle = 300;
constexpr std::uint64_t kRequested = 500;
constexpr std::uint64_t kLate = 900;
constexpr std::uint64_t kBefore = 39;
constexpr std::uint64_t kAfter = 40;
// A seq no message of the script has.
constexpr std::uint32_t kWrongSeq = 99;

// What the controller sent and the guest has yet to send.
struct Wire {
  std::deque<TimeTravelMessage> from_guest;
  std::vector<TimeTravelMessage> to_guest;
  std::vector<std::byte> shared_page;
  // Runs once, when the guest has nothing more to send: the device has its
  // reply from the guest, or whatever else the test wants to happen next.
  absl::AnyInvocable<void()> when_idle;
};

class ScriptedLink : public TimeTravelLink {
 public:
  explicit ScriptedLink(Wire *wire) : wire_(wire) {}

  absl::StatusOr<TimeTravelMessage> Receive() override {
    if (wire_->from_guest.empty() && wire_->when_idle) {
      absl::AnyInvocable<void()> action = std::move(wire_->when_idle);
      wire_->when_idle = nullptr;
      action();
    }
    if (wire_->from_guest.empty()) return absl::UnavailableError("closed");
    TimeTravelMessage message = wire_->from_guest.front();
    wire_->from_guest.pop_front();
    return message;
  }
  absl::Status Send(const TimeTravelMessage &message) override {
    wire_->to_guest.push_back(message);
    return absl::OkStatus();
  }
  absl::Status SendStartAck(const TimeTravelMessage &ack,
                            std::span<const std::byte> page) override {
    wire_->to_guest.push_back(ack);
    wire_->shared_page.assign(page.begin(), page.end());
    return absl::OkStatus();
  }

 private:
  Wire *wire_;
};

TimeTravelMessage Msg(TimeTravelOp op, std::uint32_t seq,
                      std::uint64_t time = 0) {
  return {.op = op, .seq = seq, .time = time};
}

// The guest's end: each message it sends takes the next seq, from 1.
class Guest {
 public:
  explicit Guest(Wire *wire) : wire_(wire) { Send(TimeTravelOp::kStart); }

  // The seq the next message will carry.
  std::uint32_t next_seq() const { return seq_; }

  void Send(TimeTravelOp op, std::uint64_t time = 0) {
    wire_->from_guest.push_back(Msg(op, seq_++, time));
  }
  void SendAckOfRun(std::uint32_t run_seq) {
    wire_->from_guest.push_back(Msg(kAck, run_seq));
  }
  // REQUEST and WAIT, and the ACK of the first RUN: the guest idles until
  // `time`.
  void IdleUntil(std::uint64_t time) {
    Send(TimeTravelOp::kRequest, time);
    Send(TimeTravelOp::kWait);
    SendAckOfRun(1);
  }

 private:
  Wire *wire_;
  std::uint32_t seq_ = 1;
};

class ControllerTest : public ::testing::Test {
 protected:
  ControllerTest() : guest_(&wire_) {}

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(controller_,
                         TimeTravelController::Create(
                             std::make_unique<ScriptedLink>(&wire_), kEpoch));
  }

  // A completion that records its name and the time it ran at.
  TimeTravelController::Completion Record(char name) {
    return [this, name] {
      fired_.emplace_back(name, controller_->now());
      return absl::OkStatus();
    };
  }

  Wire wire_;
  Guest guest_;
  std::unique_ptr<TimeTravelController> controller_;
  std::vector<std::pair<char, std::uint64_t>> fired_;
  std::vector<absl::Status> release_results_;
};

TEST(Create, RefusesNoLink) {
  EXPECT_EQ(TimeTravelController::Create(nullptr, 0).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, StartAcksWithAMessageModePageAndTheClientId) {
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kUnavailable);
  EXPECT_THAT(wire_.to_guest, ElementsAre(Msg(kAck, 1, 0)));
  ASSERT_EQ(wire_.shared_page.size(), kSchedshmHeaderBytes);
  std::array<std::byte, sizeof(std::uint32_t)> raw = {};
  std::ranges::copy(std::span(wire_.shared_page).first(raw.size()),
                    raw.begin());
  auto version = std::bit_cast<std::uint32_t>(raw);
  EXPECT_NE(version, kSchedshmVersion);
}

// A watcher outside is told after each message the guest sent and each one the
// host sent, with the virtual time and the count of the guest's messages, so
// that it can tell a guest that steps from one that is stuck (F4021).
TEST_F(ControllerTest, TheProgressHookSeesTimeAndMessagesAfterEachStep) {
  std::vector<std::pair<std::uint64_t, std::uint64_t>> seen;
  controller_->SetProgressHook(
      [&seen](std::uint64_t now, std::uint64_t messages) {
        seen.emplace_back(now, messages);
      });
  guest_.IdleUntil(kRequested);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kUnavailable);
  ASSERT_FALSE(seen.empty());
  EXPECT_EQ(seen.back(),
            std::make_pair(std::uint64_t{kRequested}, std::uint64_t{4}));
}

TEST_F(ControllerTest, RequestThenWaitGetsRunAtTheRequestedTime) {
  guest_.IdleUntil(kRequested);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kUnavailable);
  EXPECT_THAT(wire_.to_guest,
              ElementsAre(Msg(kAck, 1), Msg(kAck, 2), Msg(kAck, 3),
                          Msg(TimeTravelOp::kRun, 1, kRequested)));
  EXPECT_EQ(controller_->now(), kRequested);
}

TEST_F(ControllerTest, ACompletionBeforeTheRequestRunsFirst) {
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('a')).ok());
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kEarly)));
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kRequested));
}

TEST_F(ControllerTest, ACompletionMayScheduleAnotherBeforeTheRequest) {
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [this] {
                               fired_.emplace_back('a', controller_->now());
                               return controller_->Schedule(kMiddle,
                                                            Record('b'));
                             })
                  .ok());
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kEarly), Pair('b', kMiddle)));
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kRequested));
}

TEST_F(ControllerTest, ACompletionAfterTheRequestWaits) {
  ASSERT_TRUE(controller_->Schedule(kLate, Record('a')).ok());
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_, IsEmpty());
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kRequested));
}

TEST_F(ControllerTest, CompletionsAtTheSameTimeRunInInsertionOrder) {
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('a')).ok());
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('b')).ok());
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('c')).ok());
  guest_.IdleUntil(kEarly);
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kEarly), Pair('b', kEarly),
                                  Pair('c', kEarly)));
}

TEST_F(ControllerTest, AFailingCompletionEndsRunWithItsStatus) {
  ASSERT_TRUE(
      controller_->Schedule(kEarly, [] { return absl::DataLossError("disk"); })
          .ok());
  guest_.IdleUntil(kRequested);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kDataLoss);
}

TEST_F(ControllerTest, GetAnswersWithTheControllersTime) {
  guest_.IdleUntil(kRequested);
  std::uint32_t get_seq = guest_.next_seq();
  guest_.Send(TimeTravelOp::kGet);
  controller_->Run().IgnoreError();
  EXPECT_EQ(wire_.to_guest.back(), Msg(kAck, get_seq, kRequested));
}

TEST_F(ControllerTest, UpdateMovesTimeForwardAndGetTodIsTheEpoch) {
  guest_.Send(TimeTravelOp::kUpdate, kAfter);
  guest_.Send(TimeTravelOp::kGet);
  guest_.Send(TimeTravelOp::kGetTod);
  controller_->Run().IgnoreError();
  EXPECT_THAT(wire_.to_guest,
              ElementsAre(Msg(kAck, 1), Msg(kAck, 2), Msg(kAck, 3, kAfter),
                          Msg(kAck, 4, kEpoch)));
}

TEST_F(ControllerTest, UpdateBeforeNowIsAnError) {
  guest_.Send(TimeTravelOp::kUpdate, kAfter);
  guest_.Send(TimeTravelOp::kUpdate, kBefore);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(controller_->now(), kAfter);
}

TEST_F(ControllerTest, ARequestBeforeNowIsAnError) {
  guest_.Send(TimeTravelOp::kUpdate, kAfter);
  guest_.Send(TimeTravelOp::kRequest, kBefore);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, ScheduleBeforeNowIsAnError) {
  guest_.Send(TimeTravelOp::kUpdate, kAfter);
  controller_->Run().IgnoreError();
  EXPECT_EQ(controller_->Schedule(kBefore, Record('a')).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, AWrongAckSeqForRunIsAnError) {
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  guest_.SendAckOfRun(kWrongSeq);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, NothingButTheAckMayFollowARun) {
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  guest_.Send(TimeTravelOp::kGet);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, AMessageBeforeStartIsAnError) {
  wire_.from_guest.clear();
  guest_.Send(TimeTravelOp::kGet);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ControllerTest, AControllerOnlyOpFromTheGuestIsAnError) {
  guest_.Send(TimeTravelOp::kRun, kEarly);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kInvalidArgument);
}

// What the guest does when a completion kicks it (virtio_uml.c, via
// time_travel_add_irq_event in arch/um/kernel/time.c): GET, then REQUEST at
// the time it got, before the controller may send RUN.
TEST_F(ControllerTest, AWakingCompletionHoldsTheRunUntilReleased) {
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [this] {
                               fired_.emplace_back('a', controller_->now());
                               controller_->Hold();
                               return absl::OkStatus();
                             })
                  .ok());
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  std::uint32_t get_seq = guest_.next_seq();
  guest_.Send(TimeTravelOp::kGet);
  guest_.Send(TimeTravelOp::kRequest, kEarly);
  wire_.when_idle = [&] {
    release_results_.push_back(controller_->Release());
    guest_.SendAckOfRun(1);
  };
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kUnavailable);
  EXPECT_THAT(release_results_, ElementsAre(absl::OkStatus()));
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kEarly)));
  EXPECT_THAT(wire_.to_guest,
              ElementsAre(Msg(kAck, 1), Msg(kAck, 2), Msg(kAck, 3),
                          Msg(kAck, get_seq, kEarly), Msg(kAck, get_seq + 1),
                          Msg(TimeTravelOp::kRun, 1, kEarly)));
}

TEST_F(ControllerTest, HoldsCountAndEachNeedsItsRelease) {
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [this] {
                               controller_->Hold();
                               controller_->Hold();
                               return absl::OkStatus();
                             })
                  .ok());
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  guest_.Send(TimeTravelOp::kRequest, kEarly);
  std::vector<std::size_t> sent_after_release;
  wire_.when_idle = [&] {
    release_results_.push_back(controller_->Release());
    sent_after_release.push_back(wire_.to_guest.size());
    release_results_.push_back(controller_->Release());
    sent_after_release.push_back(wire_.to_guest.size());
  };
  controller_->Run().IgnoreError();
  EXPECT_THAT(release_results_,
              ElementsAre(absl::OkStatus(), absl::OkStatus()));
  // ACKs of START, REQUEST, WAIT and the second REQUEST, then the RUN.
  EXPECT_THAT(sent_after_release, ElementsAre(4u, 5u));
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kEarly));
}

TEST_F(ControllerTest, ACompletionDueWhileHeldWaitsForTheRelease) {
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [this] {
                               fired_.emplace_back('a', controller_->now());
                               controller_->Hold();
                               return absl::OkStatus();
                             })
                  .ok());
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('b')).ok());
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  guest_.Send(TimeTravelOp::kRequest, kEarly);
  std::vector<std::size_t> fired_before_release;
  wire_.when_idle = [&] {
    fired_before_release.push_back(fired_.size());
    release_results_.push_back(controller_->Release());
  };
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_before_release, ElementsAre(1u));
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kEarly), Pair('b', kEarly)));
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kEarly));
}

TEST_F(ControllerTest, PendingWorkIsAQueuedCompletionOrAHold) {
  EXPECT_FALSE(controller_->HasPending());
  ASSERT_TRUE(controller_->Schedule(kEarly, Record('a')).ok());
  EXPECT_TRUE(controller_->HasPending());
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  // The completion has run, so nothing is queued.
  EXPECT_FALSE(controller_->HasPending());
  controller_->Hold();
  EXPECT_TRUE(controller_->HasPending());
  ASSERT_TRUE(controller_->Release().ok());
  EXPECT_FALSE(controller_->HasPending());
}

TEST_F(ControllerTest, ReleaseWithoutHoldIsAnError) {
  EXPECT_EQ(controller_->Release().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(ControllerTest, BroadcastIsAckedWithItsSeq) {
  std::uint32_t seq = guest_.next_seq();
  guest_.Send(TimeTravelOp::kBroadcast, kLate);
  controller_->Run().IgnoreError();
  EXPECT_EQ(wire_.to_guest.back(), Msg(kAck, seq));
}

TEST_F(ControllerTest, WaitWithoutARequestIsAnError) {
  guest_.Send(TimeTravelOp::kWait);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(ControllerTest, TheLatestRequestWins) {
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kRequest, kLate);
  guest_.Send(TimeTravelOp::kWait);
  guest_.SendAckOfRun(1);
  controller_->Run().IgnoreError();
  EXPECT_EQ(wire_.to_guest.back(), Msg(TimeTravelOp::kRun, 1, kLate));
}

TEST_F(ControllerTest, ASecondWaitGetsTheNextRunSeqAndFiresLateCompletions) {
  ASSERT_TRUE(controller_->Schedule(kLate, Record('a')).ok());
  guest_.IdleUntil(kRequested);
  guest_.Send(TimeTravelOp::kRequest, kLate + kRequested);
  guest_.Send(TimeTravelOp::kWait);
  guest_.SendAckOfRun(2);
  controller_->Run().IgnoreError();
  EXPECT_THAT(fired_, ElementsAre(Pair('a', kLate)));
  EXPECT_EQ(wire_.to_guest.back(),
            Msg(TimeTravelOp::kRun, 2, kLate + kRequested));
}

TEST_F(ControllerTest, ACompletionRunsBeforeTheRunIsSent) {
  std::vector<std::size_t> sent_when_fired;
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [&] {
                               sent_when_fired.push_back(wire_.to_guest.size());
                               return absl::OkStatus();
                             })
                  .ok());
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  // The ACKs of START, REQUEST and WAIT, and no RUN yet.
  EXPECT_THAT(sent_when_fired, ElementsAre(3u));
}

TEST_F(ControllerTest, GetIsNowNotTheLastRequest) {
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kUpdate, kAfter);
  std::uint32_t get_seq = guest_.next_seq();
  guest_.Send(TimeTravelOp::kGet);
  controller_->Run().IgnoreError();
  EXPECT_EQ(wire_.to_guest.back(), Msg(kAck, get_seq, kAfter));
}

TEST_F(ControllerTest, AClosedSocketEndsWithAnError) {
  guest_.Send(TimeTravelOp::kGet);
  EXPECT_EQ(controller_->Run().code(), absl::StatusCode::kUnavailable);
}

// What a killed host reports: every message in both directions with the
// virtual time it went at, and what the controller was waiting for.
TEST_F(ControllerTest, TheTraceHoldsEveryMessageOfARunWithTheTimeItWentAt) {
  guest_.IdleUntil(kRequested);
  controller_->Run().IgnoreError();
  EXPECT_THAT(controller_->trace().Lines(),
              ElementsAre("guest->host START time=0 seq=1 now=0",
                          "host->guest ACK time=0 seq=1 now=0",
                          "guest->host REQUEST time=500 seq=2 now=0",
                          "host->guest ACK time=0 seq=2 now=0",
                          "guest->host WAIT time=0 seq=3 now=0",
                          "host->guest ACK time=0 seq=3 now=0",
                          "host->guest RUN time=500 seq=1 now=500",
                          "guest->host ACK time=0 seq=1 now=500"));
  EXPECT_EQ(controller_->DescribeState(), "waiting for a guest message");
}

TEST_F(ControllerTest, TheStateNamesTheRunWhoseAckIsAwaited) {
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  controller_->Run().IgnoreError();
  EXPECT_EQ(controller_->DescribeState(),
            "waiting for the guest's ACK of RUN seq 1");
}

TEST_F(ControllerTest, TheStateNamesAWaitHeldByACompletion) {
  ASSERT_TRUE(controller_
                  ->Schedule(kEarly,
                             [this] {
                               controller_->Hold();
                               return absl::OkStatus();
                             })
                  .ok());
  guest_.Send(TimeTravelOp::kRequest, kRequested);
  guest_.Send(TimeTravelOp::kWait);
  controller_->Run().IgnoreError();
  EXPECT_EQ(controller_->DescribeState(),
            "holding a WAIT (request 500 ns, holds=1)");
}

}  // namespace
}  // namespace dcfs
