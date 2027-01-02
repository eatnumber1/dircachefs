// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof of these, and none tried: each has coroutines that wait, and crux
// ends in absl::Mutex, the lock of their inbox (inline_io_test.cc).
#include "dcfs/ring_dispatch.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/fuse.h>
// The SIG* names: include-cleaner looks for them in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <signal.h>
// WUNTRACED: include-cleaner attributes the POSIX macros to this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro is defined here.
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "fusewire/ring_slot.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ringwork/co.h"
#include "ringwork/inbox.h"
#include "ringwork/io.h"
#include "ringwork/testonly/fake_io.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::ResultOf;

// chosen: room for the replies here.
constexpr size_t kRoom = 64;

// Answers each request as the test says, and writes down what it has done.
class FakeHandler final : public RequestHandler {
 public:
  // `interrupts` outlives this.
  explicit FakeHandler(Interrupts &interrupts) : interrupts_(interrupts) {}

  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    heard.push_back(interrupts_.Interrupted());
    while_serving();
    FuseRequest reply(sink, request);
    Answer(request, reply);
    // After the reply, which must not have changed the request.
    Record(request);
  }
  bool AfterRequest() override {
    log += '.';
    after_reply();
    if (work > 0) --work;
    return work > 0;
  }
  bool ForgetsFirst() const override { return forgets_first; }
  absl::StatusOr<InitChoice> Init(const InitOffer & /*offer*/) override {
    return UnimplementedErrorBuilder() << "No INIT comes over a ring";
  }
  void Destroy() override {}
  // RingWork::end_check: fails once it has passed `good_checks` times.
  absl::Status Check() {
    if (good_checks == 0) return DataLossErrorBuilder() << "fsync";
    --good_checks;
    return absl::OkStatus();
  }

  // The reply: an errno, or else a text.
  int error = 0;
  std::string text;
  bool forgets_first = false;
  // How many pieces of its own work it has.
  int work = 0;
  int good_checks = std::numeric_limits<int>::max();
  // Called in each Serve, and in each AfterRequest.
  absl::AnyInvocable<void()> while_serving = [] {};
  absl::AnyInvocable<void()> after_reply = [] {};

  // The names of the lookups that it has served, and a dot for each
  // AfterRequest.
  std::string log;
  // Whether each request was interrupted as it began.
  std::vector<bool> heard;
  // The nodes forgotten.
  std::vector<uint64_t> forgotten;

 private:
  void Answer(const DecodedRequest &request, FuseRequest &reply) const {
    if (!std::holds_alternative<LookupRequest>(request.body)) {
      reply.ReplyNone();
    } else if (error == ENOSYS) {
      EXPECT_THAT(reply.ReplyUnsupported(), IsOk());
    } else if (error != 0) {
      EXPECT_THAT(reply.ReplyErrno(error), IsOk());
    } else {
      EXPECT_THAT(reply.ReplyBuf(text), IsOk());
    }
  }
  void Record(const DecodedRequest &request) {
    if (const auto *lookup = std::get_if<LookupRequest>(&request.body)) {
      log += lookup->name;
    }
    if (const auto *batch = std::get_if<BatchForgetRequest>(&request.body)) {
      for (const ForgetOne &one : batch->forgets) {
        forgotten.push_back(one.nodeid);
      }
    }
  }

  Interrupts &interrupts_;
};

DecodedRequest LookupOf(std::string_view name) {
  return {.header = {.opcode = FUSE_LOOKUP, .unique = 1},
          .body = LookupRequest{.name = name}};
}

int ErrnoOf(const absl::StatusOr<size_t> &answer) {
  return StatusToErrno(answer.status());
}

// Of a slot that is given to no kernel.
class NoOwner final : public fusewire::SlotOwner {
 public:
  void Fetched(fusewire::RingSlot &, const absl::Status &) override {}
};

// The kernel's side of a slot that is registered: gives it a LOOKUP of `name`.
class LookupComes final : public co::Io {
 public:
  explicit LookupComes(std::string_view name) : name_(name) {}

  std::optional<int> Submit(co::Operation &operation) override {
    std::optional<co::RingEntry> entry = operation.Entry();
    if (!entry.has_value()) return -EINVAL;
    std::span<const iovec> buffers = SpanOf(
        // An entry holds an address as a number.
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        reinterpret_cast<const iovec *>(entry->sqe.addr), entry->sqe.len);
    auto *headers = static_cast<fuse_uring_req_header *>(buffers[0].iov_base);
    // A name ends in a null character.
    size_t size = name_.size() + 1;
    fuse_in_header header = {};
    header.len = static_cast<uint32_t>(sizeof(header) + size);
    header.opcode = FUSE_LOOKUP;
    Store(headers->in_out, header);
    headers->ring_ent_in_out.payload_sz = static_cast<uint32_t>(size);
    name_.copy(static_cast<char *>(buffers[1].iov_base), name_.size());
    return 0;
  }
  void Cancel(co::Operation & /*operation*/) override {}
  co::Inbox &inbox() override { return inbox_; }

 private:
  std::string_view name_;
  co::Inbox inbox_{[] {}};
};

FileDescriptor NewEventFd() {
  absl::StatusOr<FileDescriptor> fd = syscalls::eventfd(0);
  CHECK_OK(fd);
  return *std::move(fd);
}

bool IsReadable(const FileDescriptor &fd) {
  absl::StatusOr<int16_t> events = syscalls::poll(fd, POLLIN, 0);
  CHECK_OK(events);
  return *events != 0;
}

class RingDispatchTest : public ::testing::Test {
 protected:
  using Answering = co::Request<absl::StatusOr<size_t>>;

  // Where FakeIo has the wait of the one watch and that for the stop, and then
  // the call of a turn.
  static constexpr size_t kWatch = 0;
  static constexpr size_t kStop = 1;
  static constexpr size_t kWaits = 2;
  static constexpr size_t kCall = kWaits;

  void SetUp() override { work_.Start(); }
  void TearDown() override {
    if (work_.result().has_value()) return;
    work_.Cancel();
    EndWaits();
    EXPECT_THAT(work_.result(), Optional(ResultOf(StatusToErrno, ECANCELED)));
  }

  // Has the thread of the ring do all that has come to it.
  void RunThread() {
    while (std::exchange(woken_, false)) io_.inbox().FinishAnswered();
  }
  // How many calls the pool has been given: all but the waits for descriptors,
  // which began before.
  size_t calls() const { return io_.in_flight() - kWaits; }
  // Has the pool make the one call that it was given.
  void MakeTurn() {
    ASSERT_THAT(calls(), Eq(1));
    io_.Finish(kCall);
    RunThread();
  }
  // Has the wait at `index` find its descriptor, `fd`, readable.
  void MakeReadable(const FileDescriptor &fd, size_t index) {
    ASSERT_THAT(syscalls::eventfd_write(fd, 1), IsOk());
    io_.Finish(index);
    RunThread();
  }
  // Has the waits end that were cancelled.
  void EndWaits() {
    while (io_.in_flight() > 0 && io_.cancelled(0)) {
      io_.FinishWith(0, -ECANCELED);
      RunThread();
    }
  }
  // Has Work end once its turns are over.
  void EndWork() {
    EndWaits();
    // What is left is the one that shows that the replies are out.
    ASSERT_THAT(io_.in_flight(), Eq(1));
    EXPECT_FALSE(IsReadable(stopped_));
    EXPECT_FALSE(work_.result().has_value());
    io_.Finish(0);
    RunThread();
  }
  // The answer to `request`, which is the only one.
  absl::StatusOr<size_t> AnswerNow(const DecodedRequest &request) {
    Answering answering(io_, dispatch_.Answer(request, out_));
    answering.Start();
    RunThread();
    MakeTurn();
    return answering.result().value_or(absl::InternalError("It waits"));
  }

  RingWork Beside() {
    return {.watches = {{{.fd = &watched_,
                          .on_readable = [this] { OnWatched(); }}}},
            .end_check = [this] { return handler_.Check(); },
            .stop = stop_,
            .stopped = stopped_};
  }
  void OnWatched() {
    handler_.log += 'w';
    EXPECT_THAT(syscalls::eventfd_read(watched_), IsOk());
  }

  std::array<char, kRoom> out_ = {};
  NoOwner owner_;
  FileDescriptor no_device_;
  // Has no request, so what it has cannot be decoded.
  fusewire::RingSlot slot_{no_device_, /*queue=*/0, kRoom, owner_};
  ProcDir proc_;
  RingInterrupts interrupts_{proc_};
  FakeHandler handler_{interrupts_};
  // Each call waits in `io_` until the test has it made.
  bool woken_ = false;
  co::FakeIo io_{[this] { woken_ = true; }};
  FileDescriptor watched_ = NewEventFd();
  FileDescriptor stop_ = NewEventFd();
  FileDescriptor stopped_ = NewEventFd();
  RingDispatch dispatch_{handler_, interrupts_, Beside()};
  co::Request<absl::Status> work_{io_, dispatch_.Work()};
};

TEST_F(RingDispatchTest, AnErrorIsTheAnswer) {
  // The kernel asks no more for what gets ENOSYS, so it has to arrive as that.
  for (int error : {ENOENT, ENOSYS}) {
    handler_.error = error;
    EXPECT_THAT(AnswerNow(LookupOf("a")), ResultOf(ErrnoOf, Eq(error)));
  }
}

TEST_F(RingDispatchTest, AReplyThatDoesNotFitIsAnError) {
  handler_.text = std::string(kRoom + 1, 'a');
  EXPECT_THAT(AnswerNow(LookupOf("a")), ResultOf(ErrnoOf, Eq(EIO)));
  EXPECT_THAT(out_, Each('\0'));
}

// The kernel sends one as a request when it gives up an entry of a listing.
TEST_F(RingDispatchTest, AForgetThatIsARequestIsAnsweredWithNothing) {
  EXPECT_THAT(AnswerNow({.header = {.opcode = FUSE_FORGET},
                         .body = ForgetRequest{.nlookup = 1}}),
              IsOkAndHolds(0));
}

TEST_F(RingDispatchTest, ForgetsComeInOneTurn) {
  auto forgets = std::to_array<ForgetOne>(
      {{.nodeid = 2, .nlookup = 1}, {.nodeid = 1, .nlookup = 1}});
  co::Request<absl::Status> request(io_, dispatch_.Forget(forgets));
  request.Start();
  RunThread();
  MakeTurn();
  EXPECT_THAT(request.result(), Optional(IsOk()));
  EXPECT_THAT(handler_.forgotten, ElementsAre(2, 1));
}

// An INTERRUPT cancels the coroutine, and only the handler may end the request
// for it. One is served, the other waits for its turn. The turns come one after
// another, in the order of the requests.
TEST_F(RingDispatchTest, AnInterruptedHandlerHearsItAndGoesOn) {
  handler_.text = "whole";
  DecodedRequest request = LookupOf("a");
  Answering served(io_, dispatch_.Answer(request, out_));
  Answering waits(io_, dispatch_.Answer(request, out_));
  Answering other(io_, dispatch_.Answer(request, out_));
  served.Start();
  waits.Start();
  other.Start();
  RunThread();
  served.Cancel();
  waits.Cancel();
  RunThread();
  for (Answering *each : {&served, &waits, &other}) {
    ASSERT_THAT(calls(), Eq(1));
    EXPECT_FALSE(io_.cancelled(kCall));
    MakeTurn();
    EXPECT_THAT(each->result(), Optional(IsOkAndHolds(handler_.text.size())));
  }
  EXPECT_THAT(handler_.heard, ElementsAre(true, true, false));
  // Nobody is served now.
  EXPECT_FALSE(interrupts_.Interrupted());
}

TEST_F(RingDispatchTest, TheReplyGoesOutBeforeTheHandlersOwnWork) {
  DecodedRequest request = LookupOf("a");
  Answering answering(io_, dispatch_.Answer(request, out_));
  handler_.after_reply = [&] {
    // The thread of the ring goes on while the pool's is here.
    RunThread();
    EXPECT_THAT(answering.result(), Optional(IsOkAndHolds(0)));
  };
  answering.Start();
  RunThread();
  MakeTurn();
  // No work is left, so none goes on.
  EXPECT_EQ(handler_.log, "a.");
  EXPECT_THAT(calls(), Eq(0));
}

TEST_F(RingDispatchTest, WorkThatIsLeftGoesOnAndLetsARequestPass) {
  constexpr int kPieces = 3;
  handler_.work = kPieces;
  EXPECT_THAT(AnswerNow(LookupOf("a")), IsOk());
  // The next piece has been given to the pool. A request comes meanwhile.
  DecodedRequest request = LookupOf("b");
  Answering answering(io_, dispatch_.Answer(request, out_));
  answering.Start();
  RunThread();
  MakeTurn();
  MakeTurn();
  EXPECT_EQ(handler_.log, "a..b.");
  EXPECT_THAT(answering.result(), Optional(IsOk()));
  EXPECT_THAT(calls(), Eq(0));
}

// The one that is served when the connection ends is served to its end, and no
// other begins: the call of the next one is dropped.
TEST_F(RingDispatchTest, TheEndLetsNoTurnBegin) {
  DecodedRequest request = LookupOf("a");
  Answering begun(io_, dispatch_.Answer(request, out_));
  Answering waits(io_, dispatch_.Answer(request, out_));
  Answering waits_too(io_, dispatch_.Answer(request, out_));
  begun.Start();
  waits.Start();
  waits_too.Start();
  RunThread();
  work_.Cancel();
  MakeTurn();
  Answering late(io_, dispatch_.Answer(request, out_));
  late.Start();
  RunThread();
  EXPECT_EQ(handler_.log, "a.");
  EXPECT_THAT(begun.result(), Optional(IsOk()));
  EXPECT_THAT(waits.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
  EXPECT_THAT(waits_too.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
  EXPECT_THAT(late.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
}

// A piece of the handler's own work is nobody's turn.
TEST_F(RingDispatchTest, ThePoolMayDropTheHandlersOwnWork) {
  handler_.work = 2;
  EXPECT_THAT(AnswerNow(LookupOf("a")), IsOk());
  work_.Cancel();
  ASSERT_THAT(calls(), Eq(1));
  io_.FinishWith(kCall, -ECANCELED);
  RunThread();
  EXPECT_EQ(handler_.log, "a.");
}

// Then nothing would ever make the turn.
TEST_F(RingDispatchTest, AConnectionThatEndsBeforeWorkBeginsLeavesNoRequest) {
  RingDispatch dispatch(handler_, interrupts_, Beside());
  DecodedRequest request = LookupOf("a");
  Answering answering(io_, dispatch.Answer(request, out_));
  answering.Start();
  answering.Cancel();
  RunThread();
  EXPECT_THAT(answering.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
}

// The name is where the reply goes, and the handler reads it after the reply.
TEST_F(RingDispatchTest, TheReplyGoesToTheSlotOfTheRequest) {
  LookupComes kernel("name");
  slot_.Fetch(kernel);
  handler_.text = "the reply";
  Answering answering(io_, dispatch_.Serve(slot_));
  answering.Start();
  RunThread();
  MakeTurn();
  EXPECT_THAT(answering.result(), Optional(IsOkAndHolds(handler_.text.size())));
  EXPECT_EQ(handler_.log, "name.");
  EXPECT_EQ(
      std::string_view(slot_.reply_payload().data(), handler_.text.size()),
      handler_.text);
}

TEST_F(RingDispatchTest, WhatCannotBeDecodedIsRefusedWithoutTheHandler) {
  // The second is not logged.
  for (int i = 0; i < 2; ++i) {
    Answering answering(io_, dispatch_.Serve(slot_));
    answering.Start();
    RunThread();
    EXPECT_THAT(answering.result(), Optional(ResultOf(ErrnoOf, EIO)));
  }
  EXPECT_THAT(calls(), Eq(0));
  EXPECT_THAT(handler_.heard, IsEmpty());
}

TEST_F(RingDispatchTest, ForgetsComeFirstOnceTheHandlerHasAskedForThat) {
  handler_.forgets_first = true;
  EXPECT_FALSE(dispatch_.ForgetsFirst(slot_));
  EXPECT_THAT(AnswerNow(LookupOf("a")), IsOk());
  EXPECT_TRUE(dispatch_.ForgetsFirst(slot_));
  handler_.forgets_first = false;
  EXPECT_THAT(AnswerNow(LookupOf("a")), IsOk());
  EXPECT_FALSE(dispatch_.ForgetsFirst(slot_));
}

// What `interrupts` says of a request of `caller`.
bool IsKilled(RingInterrupts &interrupts, pid_t caller, bool interrupted) {
  std::atomic<bool> flag = interrupted;
  interrupts.Listen(&flag);
  interrupts.Begin(/*unique=*/1, static_cast<uint32_t>(caller));
  bool killed = interrupts.Killed();
  interrupts.End();
  interrupts.Listen(nullptr);
  return killed;
}

// The child stands in for a caller: stopped, it keeps its SIGTERM pending.
TEST(RingInterruptsTest, ACallerThatASignalEndsIsKilled) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  RingInterrupts interrupts(proc);
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    LogIfFailed(syscalls::kill(syscalls::getpid(), SIGSTOP),
                "the child is not stopped");
    syscalls::_exit(0);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(child, &status, WUNTRACED), IsOk());
  EXPECT_FALSE(IsKilled(interrupts, child, true));
  ASSERT_THAT(syscalls::kill(child, SIGTERM), IsOk());
  EXPECT_TRUE(IsKilled(interrupts, child, true));
  EXPECT_FALSE(IsKilled(interrupts, child, false));
  // The kernel's own requests have no caller.
  EXPECT_FALSE(IsKilled(interrupts, 0, true));
  ASSERT_THAT(syscalls::kill(child, SIGKILL), IsOk());
  ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOk());
  EXPECT_FALSE(IsKilled(interrupts, child, true));
}

TEST_F(RingDispatchTest, AWatchedDescriptorTakesATurnEachTime) {
  MakeReadable(watched_, kWatch);
  EXPECT_EQ(handler_.log, "");
  // The wait for the stop is the first now, and then the call. In its place
  // comes a new wait.
  ASSERT_THAT(io_.in_flight(), Eq(2));
  io_.Finish(1);
  RunThread();
  EXPECT_EQ(handler_.log, "w.");
  ASSERT_THAT(io_.in_flight(), Eq(2));
  MakeReadable(watched_, 1);
  io_.Finish(1);
  RunThread();
  EXPECT_EQ(handler_.log, "w.w.");
}

// A program must not hear of a change that was made that the connection ended.
TEST_F(RingDispatchTest, AStopInAChangeLetsItsReplyOutFirst) {
  handler_.text = "made";
  // The thread of the ring hears of it while the change is made.
  handler_.while_serving = [this] { MakeReadable(stop_, kStop); };
  DecodedRequest request = LookupOf("a");
  Answering changing(io_, dispatch_.Answer(request, out_));
  Answering waits(io_, dispatch_.Answer(request, out_));
  changing.Start();
  waits.Start();
  RunThread();
  ASSERT_THAT(calls(), Eq(1));
  io_.Finish(kCall);
  RunThread();
  EXPECT_THAT(changing.result(), Optional(IsOkAndHolds(handler_.text.size())));
  EXPECT_THAT(waits.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
  // No dot: a stop waits for no disk.
  EXPECT_EQ(handler_.log, "a");
  EndWork();
  EXPECT_TRUE(IsReadable(stopped_));
  EXPECT_THAT(work_.result(), Optional(IsOk()));
}

TEST_F(RingDispatchTest, AStopEndsTheWorkThatWaitsForARequest) {
  MakeReadable(stop_, kStop);
  EndWork();
  EXPECT_TRUE(IsReadable(stopped_));
  EXPECT_THAT(work_.result(), Optional(IsOk()));
}

// It comes back: the descriptor stays readable for the next run.
TEST_F(RingDispatchTest, AStopLeavesWhatAWatchHasFound) {
  DecodedRequest request = LookupOf("a");
  Answering changing(io_, dispatch_.Answer(request, out_));
  changing.Start();
  RunThread();
  MakeReadable(watched_, kWatch);
  // Without the watch's wait the one for the stop is the first.
  MakeReadable(stop_, 0);
  ASSERT_THAT(io_.in_flight(), Eq(1));
  io_.Finish(0);
  RunThread();
  EXPECT_EQ(handler_.log, "a");
  EndWork();
  EXPECT_THAT(work_.result(), Optional(IsOk()));
}

// Without a watch, whose wait has to end first, the turns are over before the
// requests have taken their answers.
class RingDispatchUnwatchedTest : public RingDispatchTest {
 protected:
  // After the waits of the fixture's.
  static constexpr size_t kOwnStop = kWaits;

  // Stops it while a turn is with the pool, which then makes that.
  void StopInATurn() {
    unwatched_work_.Start();
    answering_.Start();
    RunThread();
    MakeReadable(stop_, kOwnStop);
    ASSERT_THAT(calls(), Eq(1));
    io_.Finish(kCall);
    // It waits for the answer before it does more.
    EXPECT_THAT(calls(), Eq(0));
    EXPECT_FALSE(answering_.result().has_value());
  }
  RingWork Unwatched() {
    RingWork work = Beside();
    work.watches = {};
    return work;
  }

  DecodedRequest request_ = LookupOf("a");
  RingDispatch unwatched_{handler_, interrupts_, Unwatched()};
  co::Request<absl::Status> unwatched_work_{io_, unwatched_.Work()};
  Answering answering_{io_, unwatched_.Answer(request_, out_)};
};

TEST_F(RingDispatchUnwatchedTest, AStopWaitsForTheAnswers) {
  StopInATurn();
  RunThread();
  EXPECT_THAT(answering_.result(), Optional(IsOk()));
  ASSERT_THAT(calls(), Eq(1));
  EXPECT_FALSE(IsReadable(stopped_));
  io_.Finish(kCall);
  RunThread();
  EXPECT_TRUE(IsReadable(stopped_));
  EXPECT_THAT(unwatched_work_.result(), Optional(IsOk()));
}

TEST_F(RingDispatchUnwatchedTest, AConnectionThatEndsMeanwhileEndsTheWait) {
  StopInATurn();
  unwatched_work_.Cancel();
  RunThread();
  EXPECT_THAT(unwatched_work_.result(),
              Optional(ResultOf(StatusToErrno, ECANCELED)));
}

// The next piece has been given to the pool, which has not begun with it.
TEST_F(RingDispatchTest, AStopLeavesTheHandlersOwnWork) {
  handler_.work = 2;
  EXPECT_THAT(AnswerNow(LookupOf("a")), IsOk());
  MakeReadable(stop_, kStop);
  ASSERT_THAT(io_.in_flight(), Eq(2));
  io_.Finish(1);
  RunThread();
  EXPECT_EQ(handler_.log, "a.");
  EndWork();
  EXPECT_THAT(work_.result(), Optional(IsOk()));
}

// The cache's storage may fail in a turn or, as an earlier run's files go,
// before one.
class RingDispatchCheckTest : public RingDispatchTest,
                              public ::testing::WithParamInterface<int> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RingDispatchCheckTest, AFailureEndsTheWorkAfterTheReply) {
  handler_.good_checks = GetParam();
  bool serves = GetParam() > 0;
  DecodedRequest request = LookupOf("a");
  Answering asks(io_, dispatch_.Answer(request, out_));
  Answering waits(io_, dispatch_.Answer(request, out_));
  asks.Start();
  waits.Start();
  RunThread();
  MakeTurn();
  EXPECT_EQ(handler_.log, serves ? "a." : "");
  EXPECT_THAT(asks.result(),
              Optional(ResultOf(ErrnoOf, serves ? 0 : ECONNABORTED)));
  EXPECT_THAT(waits.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
  EndWork();
  EXPECT_THAT(work_.result(), Optional(StatusIs(absl::StatusCode::kDataLoss)));
  // It did not stop: the connection ends because of the failure.
  EXPECT_FALSE(IsReadable(stopped_));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro code
INSTANTIATE_TEST_SUITE_P(BeforeAndAfter, RingDispatchCheckTest,
                         ::testing::Values(0, 1));

// As when an earlier run's connection ends, and its files go.
TEST_F(RingDispatchTest, AFailureInTheWorkOfAWatchEndsTheWork) {
  handler_.good_checks = 1;
  MakeReadable(watched_, kWatch);
  DecodedRequest request = LookupOf("a");
  Answering waits(io_, dispatch_.Answer(request, out_));
  waits.Start();
  RunThread();
  ASSERT_THAT(io_.in_flight(), Eq(2));
  io_.Finish(1);
  RunThread();
  EXPECT_EQ(handler_.log, "w.");
  EXPECT_THAT(waits.result(), Optional(ResultOf(ErrnoOf, ECONNABORTED)));
  EndWork();
  EXPECT_THAT(work_.result(), Optional(StatusIs(absl::StatusCode::kDataLoss)));
}

TEST_F(RingDispatchTest, AWaitThatFailsEndsTheWork) {
  io_.FinishWith(kWatch, -ENOMEM);
  RunThread();
  EndWork();
  EXPECT_THAT(work_.result(), Optional(ResultOf(StatusToErrno, ENOMEM)));
}

}  // namespace
}  // namespace dcfs
