// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_outbox.h"

#include <fcntl.h>

#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

class FakeTransport : public DeliveryTransport {
 public:
  absl::Status Deliver(const OutboxMessage &message) override {
    delivered_.push_back(message);
    if (!ack_next_ || refused_routes_.contains(message.route)) {
      return absl::UnavailableError("receiver not acknowledging");
    }
    return absl::OkStatus();
  }

  void SetAck(bool ack) { ack_next_ = ack; }
  // A receiver that is down: nothing sent to `route` is acknowledged.
  void Refuse(const std::string &route) { refused_routes_.insert(route); }
  void Accept(const std::string &route) { refused_routes_.erase(route); }
  const std::vector<OutboxMessage> &delivered() const { return delivered_; }

 private:
  bool ack_next_ = true;
  std::set<std::string> refused_routes_;
  std::vector<OutboxMessage> delivered_;
};

class OutboxTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/outbox.XXXXXX"));
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  std::string JournalPath() const { return root_ + "/journal.jsonl"; }

  // The outbox of the run in `root_`, journaling to JournalPath().
  absl::StatusOr<Outbox> OpenJournaled() {
    absl::StatusOr<Journal> opened =
        Journal::OpenFile(JournalPath(), Journal::Open::kCreate);
    if (!opened.ok()) return opened.status();
    journal_.emplace(*std::move(opened));
    return Outbox::Open(root_ + "/outbox", &*journal_);
  }

  // The journal lines so far.
  std::vector<std::string> JournalLines() const {
    absl::StatusOr<std::string> text =
        testonly::ReadFileToString(JournalPath());
    EXPECT_THAT(text, IsOk());
    if (!text.ok()) return {};
    std::vector<std::string> lines = absl::StrSplit(*text, '\n');
    lines.pop_back();  // after the last newline
    return lines;
  }

  // Records an event of an actor the outbox does not stand for (the owner, the
  // launcher's side), as the replay needs them.
  void Record(std::string action, std::string role = "",
              std::string recipient = "") {
    ASSERT_TRUE(journal_.has_value());
    ASSERT_THAT(journal_->Record({.action = std::move(action),
                                  .role = std::move(role),
                                  .recipient = std::move(recipient)}),
                IsOk());
  }

  // The owner's events up to its `complete`: the run's lifecycle the model
  // needs before the completion notice exists (foreman.tla, Complete).
  void RecordCompletedRun() {
    Record("admit");
    for (const char *role : {"worker", "reviewer"}) {
      Record("reserve", role);
      Record("spawn", role);
      Record("exit", role);
    }
    Record("complete");
  }

  // Copies the journal for the TLC replay (//formal:foreman_outbox_journals),
  // when the build asks for it.
  void ExportJournal(const std::string &name) {
    const char *dir = std::getenv("DCFS_FOREMAN_JOURNAL_DIR");
    if (dir == nullptr) return;
    ASSERT_OK_AND_ASSIGN(std::string text,
                         testonly::ReadFileToString(JournalPath()));
    ASSERT_OK_AND_ASSIGN(FileDescriptor out,
                         syscalls::open(absl::StrCat(dir, "/", name, ".jsonl"),
                                        O_WRONLY | O_CREAT | O_TRUNC, 0644));
    ASSERT_THAT(WriteAll(out, text), IsOk());
  }

  std::string root_;
  std::optional<Journal> journal_;
};

TEST_F(OutboxTest, EnqueueOfAnEscalationJournalsTheEscalate) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {.id = "escalation", .route = "Main", .body = "stuck"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());

  // formal/foreman.tla Escalate(r): the notice <<r, "escalation">> is generated
  // when the run escalates; the other notices come with admit, complete and
  // stopped, which the owner journals.
  EXPECT_THAT(JournalLines(), ElementsAre("[\"escalate\",1,\"\",\"\"]"));
}

// The message is the notice (Escalate(r) generates <<r, "escalation">>): a
// journal that says escalated while no message can ever be delivered leaves the
// notice pending forever. The message is durable first, so an enqueue that
// cannot write it records nothing.
TEST_F(OutboxTest, AnEscalationThatCannotBeWrittenIsNotJournaled) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  ASSERT_THAT(syscalls::rmdir(root_ + "/outbox"), IsOk());
  OutboxMessage msg = {.id = "escalation", .route = "Main", .body = "stuck"};
  EXPECT_THAT(outbox.Enqueue(msg), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(JournalLines(), IsEmpty());
}

// A crash between the durable message and its event leaves the message alone.
// The restart's deliver records the escalate first, or the replay would reject
// a Deliver of a notice that was never generated.
TEST_F(OutboxTest, ADeliverOfAnEscalationWhoseEventWasLostRecordsBothInOrder) {
  {
    ASSERT_OK_AND_ASSIGN(Outbox crashed,
                         Outbox::Open(root_ + "/outbox", nullptr));
    OutboxMessage msg = {.id = "escalation", .route = "Main", .body = "stuck"};
    ASSERT_THAT(crashed.Enqueue(msg), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  FakeTransport transport;
  ASSERT_THAT(outbox.RedeliverAll(transport), IsOk());
  EXPECT_THAT(JournalLines(),
              ElementsAre("[\"escalate\",1,\"\",\"\"]",
                          "[\"deliver\",1,\"escalation\",\"Main\"]"));
}

TEST_F(OutboxTest, EnqueueOfACompletionJournalsNothing) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  EXPECT_THAT(JournalLines(), IsEmpty());
}

TEST_F(OutboxTest, DeliveryJournalsTheRunTheKindAndTheRecipient) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {
      .id = "complete", .route = "Launcher", .body = "done", .run = 2};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport transport;
  ASSERT_THAT(outbox.Deliver("complete", transport), IsOk());
  EXPECT_THAT(JournalLines(),
              ElementsAre("[\"deliver\",2,\"complete\",\"Launcher\"]"));
}

TEST_F(OutboxTest, ADeliveryWithNoAckJournalsNothing) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport transport;
  transport.SetAck(false);
  ASSERT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_THAT(JournalLines(), IsEmpty());
}

TEST_F(OutboxTest, TheDeathNoticeIsNotJournaledAsAModelNotice) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  FakeTransport transport;
  ASSERT_THAT(outbox.SendDeathNoticeToMain("foreman-5", transport), IsOk());
  // foreman.tla has no notice of a foreman's death: a deliver of it would be
  // rejected by the replay.
  EXPECT_THAT(JournalLines(), IsEmpty());
}

TEST_F(OutboxTest, ANoticeToTheWrongReceiverIsRejected) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  // foreman.tla Owner(n): only the completion goes to the Launcher.
  OutboxMessage msg = {.id = "ready", .route = "Launcher", .body = "ready"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport transport;
  EXPECT_THAT(outbox.Deliver("ready", transport),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(transport.delivered(), IsEmpty());
  EXPECT_TRUE(outbox.IsPending("ready"));
}

// A deliver the journal cannot take must not lose the message: the event is
// recorded before the erase, as every journal event is before what it
// announces. /dev/full fails every write with ENOSPC (full(4)).
TEST_F(OutboxTest, ADeliverWhoseEventCannotBeRecordedKeepsTheMessage) {
  ASSERT_OK_AND_ASSIGN(
      Journal full, Journal::OpenFile("/dev/full", Journal::Open::kExisting));
  ASSERT_OK_AND_ASSIGN(Outbox outbox, Outbox::Open(root_, &full));
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport transport;
  EXPECT_THAT(outbox.Deliver("complete", transport), Not(IsOk()));
  EXPECT_TRUE(outbox.IsPending("complete"));
}

// A crash between the record and the erase leaves the message and the event.
// The restart must not deliver and record it a second time: the replay
// rejects a Deliver of a notice already heard.
TEST_F(OutboxTest, ARestartAfterTheRecordButBeforeTheEraseRecordsOnce) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport first;
  ASSERT_THAT(outbox.Deliver("complete", first), IsOk());
  // The erase that did not happen.
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());

  FakeTransport restarted;
  ASSERT_THAT(outbox.RedeliverAll(restarted), IsOk());
  EXPECT_THAT(restarted.delivered(), IsEmpty());
  EXPECT_FALSE(outbox.IsPending("complete"));
  EXPECT_THAT(JournalLines(),
              ElementsAre("[\"deliver\",1,\"complete\",\"Launcher\"]"));
}

TEST_F(OutboxTest, RedeliveryAfterARestartSendsOnlyTheUnacked) {
  {
    ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
    for (const char *id : {"escalation", "complete", "finished"}) {
      ASSERT_THAT(
          outbox.Enqueue(
              {.id = id,
               .route = std::string(id) == "complete" ? "Launcher" : "Main"}),
          IsOk());
    }
    FakeTransport transport;
    ASSERT_THAT(outbox.Deliver("complete", transport), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Outbox restarted, OpenJournaled());
  FakeTransport transport;
  ASSERT_THAT(restarted.RedeliverAll(transport), IsOk());
  ASSERT_EQ(transport.delivered().size(), 2);
  EXPECT_EQ(transport.delivered()[0].id, "escalation");
  EXPECT_EQ(transport.delivered()[1].id, "finished");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> pending,
                       restarted.ListPending());
  EXPECT_THAT(pending, IsEmpty());
}

// The scenario of formal/foreman.tla Crash, Restart and Deliver: the launcher
// dies with the completion unacknowledged; Main hears once that the foreman
// is dead and never the report; the restarted launcher gets the report.
TEST_F(OutboxTest, ADeadLaunchersReportReachesTheRestartedLauncherNotMain) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  OutboxMessage msg = {.id = "complete", .route = "Launcher", .body = "done"};
  ASSERT_THAT(outbox.Enqueue(msg), IsOk());
  FakeTransport transport;
  transport.Refuse("Launcher");
  ASSERT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kUnavailable));
  ASSERT_THAT(outbox.SendDeathNoticeToMain("foreman-5", transport), IsOk());

  transport.Accept("Launcher");
  ASSERT_THAT(outbox.RedeliverAll(transport), IsOk());

  std::vector<std::string> routes;
  for (const OutboxMessage &sent : transport.delivered()) {
    routes.push_back(absl::StrCat(sent.route, ":", sent.id));
  }
  EXPECT_THAT(routes, ElementsAre("Launcher:complete", "Main:death:foreman-5",
                                  "Launcher:complete"));
  EXPECT_FALSE(outbox.IsPending("complete"));
}

// The journals the TLC replay checks (//formal:foreman_outbox_journals): the
// outbox's events with the owner's before and the launcher's side around
// them. The launcher is a test double, so its crash, restart, wakeable and
// wait records are the test's, not the outbox's.
TEST_F(OutboxTest, ACleanDeliveryOfTheCompletionIsReplayable) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  RecordCompletedRun();
  ASSERT_THAT(
      outbox.Enqueue({.id = "complete", .route = "Launcher", .body = "done"}),
      IsOk());
  Record("wakeable");
  Record("wait", "", "Launcher");
  FakeTransport transport;
  ASSERT_THAT(outbox.Deliver("complete", transport), IsOk());
  EXPECT_THAT(JournalLines().back(),
              HasSubstr("[\"deliver\",1,\"complete\",\"Launcher\"]"));
  ExportJournal("clean");
}

TEST_F(OutboxTest, ADeliveryWithNoAckIsReplayableAndStaysPending) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  RecordCompletedRun();
  ASSERT_THAT(
      outbox.Enqueue({.id = "complete", .route = "Launcher", .body = "done"}),
      IsOk());
  Record("wakeable");
  Record("wait", "", "Launcher");
  FakeTransport transport;
  transport.SetAck(false);
  ASSERT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_TRUE(outbox.IsPending("complete"));
  EXPECT_THAT(JournalLines().back(), HasSubstr("[\"wait\",1,"));
  ExportJournal("unacked");
}

TEST_F(OutboxTest, AReportDeliveredAfterTheLauncherRestartsIsReplayable) {
  ASSERT_OK_AND_ASSIGN(Outbox outbox, OpenJournaled());
  RecordCompletedRun();
  ASSERT_THAT(
      outbox.Enqueue({.id = "complete", .route = "Launcher", .body = "done"}),
      IsOk());
  Record("wakeable");
  Record("wait", "", "Launcher");
  Record("crash");
  FakeTransport transport;
  transport.Refuse("Launcher");
  ASSERT_THAT(outbox.Deliver("complete", transport),
              StatusIs(absl::StatusCode::kUnavailable));
  ASSERT_THAT(outbox.SendDeathNoticeToMain("launcher", transport), IsOk());

  // The model's waiting set survives the crash (Wait needs the recipient not
  // waiting), so the restarted launcher does not wait again.
  Record("restart");
  transport.Accept("Launcher");
  ASSERT_THAT(outbox.RedeliverAll(transport), IsOk());
  EXPECT_FALSE(outbox.IsPending("complete"));
  EXPECT_THAT(JournalLines().back(),
              HasSubstr("[\"deliver\",1,\"complete\",\"Launcher\"]"));
  ExportJournal("restart");
}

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
