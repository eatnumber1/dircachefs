// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/ring_dispatch.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/fuse.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/blocking.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/ring_slot.h"
#include "ringwork/co.h"
#include "ringwork/event.h"
#include "ringwork/status_macros.h"
#include "ringwork/syscalls.h"

namespace dcfs {
namespace {

// Keeps a reply until the handler is done with the request, whose names and
// data are in the memory that the reply goes to. Every request but a FORGET
// gets one (FuseRequest's destructor), and that one is answered with nothing.
class KeptReply final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec> parts) override {
    std::string message;
    for (const struct iovec &part : parts) {
      message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    RET_CHECK_GE(message.size(), sizeof(fuse_out_header));
    auto header = Load<fuse_out_header>(message);
    if (header.error == 0) {
      reply_ = message.substr(sizeof(fuse_out_header));
    } else {
      reply_ = ErrnoToStatus(-header.error, "The handler's reply");
    }
    return absl::OkStatus();
  }

  absl::StatusOr<size_t> PutInto(std::span<char> out) const {
    RETURN_IF_ERROR(reply_.status());
    if (reply_->size() > out.size()) {
      return ProducedErrnoToStatus(EIO, "The reply is larger than its room");
    }
    std::ranges::copy(*reply_, out.begin());
    return reply_->size();
  }

 private:
  absl::StatusOr<std::string> reply_ = std::string();
};

// What the kernel tells a program whose connection ends.
absl::Status ConnectionEnds() {
  return ProducedErrnoToStatus(ECONNABORTED, "The connection ends");
}

}  // namespace

void RingInterrupts::Begin(uint64_t /*unique*/, uint32_t caller) {
  callers_.push_back(caller);
}

void RingInterrupts::End() { callers_.pop_back(); }

bool RingInterrupts::Interrupted() {
  return interrupted_ != nullptr && *interrupted_;
}

bool RingInterrupts::Killed() {
  if (!Interrupted()) return false;
  // Asked each time: a signal that comes after another brings no INTERRUPT of
  // its own. The caller cannot go before the reply, so the thread is its own.
  // Pinned: KernelFactsFuseInterruptTest.ADeadlySignalAfterAHarmlessOneQueuesNothingNew
  auto caller = static_cast<pid_t>(callers_.back());
  if (caller == 0) return false;
  absl::StatusOr<bool> deadly = proc_.HasADeadlySignal(caller);
  return deadly.ok() && *deadly;
}

co::Co<absl::Status> RingDispatch::TakeTurn(absl::FunctionRef<void()> call,
                                            std::atomic<bool> &interrupted) {
  if (state_ == State::kOver) co_return ConnectionEnds();
  Turn turn = {.call = call};
  turns_.push_back(&turn);
  if (turn_came_.has_value()) turn_came_->Set();
  bool cancelled = !(co_await turn.over->Wait()).ok();
  if (cancelled) {
    interrupted = true;
    // Work never begins if the connection ends first. No program has sent this
    // request then: the mount is shown to them after the start
    // (fusewire::Connection::Start).
    if (state_ == State::kBefore) {
      std::erase(turns_, &turn);
      co_return ConnectionEnds();
    }
    CO_RETURN_IF_ERROR(co_await co::Shielded(turn.over->Wait()));
  }
  co_return turn.made ? absl::OkStatus() : ConnectionEnds();
}

co::Co<absl::Status> RingDispatch::Work() {
  state_ = State::kTurns;
  auto [served, watched, waited] =
      co_await co::WhenAll(RunTurns(), FollowUntilOver(), WaitForStop());
  // The connection has ended, and with it every request.
  if (co_await co::IsCancelled()) {
    co_return ErrnoToStatus(ECANCELED, "The work beside the requests");
  }
  CO_RETURN_IF_ERROR(co_await LetRepliesOut());
  // That of the turns comes of the others' failure, if they have one.
  CO_RETURN_IF_ERROR(watched);
  CO_RETURN_IF_ERROR(waited);
  CO_RETURN_IF_ERROR(served);
  // Without an error only a stop ends the turns.
  co_return bedrock::BlockOnPurpose(
      "it waits only for a reader of an eventfd(2) that is full",
      [&] { return syscalls::eventfd_write(work_.stopped, 1); });
}

co::Co<absl::Status> RingDispatch::RunTurns() {
  absl::Status ended = co_await MakeTurns();
  state_ = State::kOver;
  for (Turn *turn : std::exchange(turns_, {})) turn->over->Set();
  watching_.Cancel();
  co_return ended;
}

co::Co<absl::Status> RingDispatch::MakeTurns() {
  while (!stopping_) {
    if (turns_.empty() && !work_left_) {
      turn_came_.emplace();
      absl::Status waited = co_await turn_came_->Wait();
      turn_came_.reset();
      CO_RETURN_IF_ERROR(waited);
      continue;
    }
    // None: the handler goes on with its own work, for no request waits.
    Turn *turn = nullptr;
    Over over;
    if (!turns_.empty()) {
      turn = turns_.front();
      turns_.pop_front();
      over = turn->over;
    }
    bool begun = false;
    absl::Status made = absl::OkStatus();
    auto make = [&] { return MakeForPool(turn, begun, made); };
    absl::StatusOr<int> called = co_await co::Blocking(make);
    // No thread had begun with the call, or it was not to be made.
    if (!begun && over != nullptr) over->Set();
    CO_RETURN_IF_ERROR(called.status());
    CO_RETURN_IF_ERROR(made);
  }
  co_return absl::OkStatus();
}

int RingDispatch::MakeForPool(Turn *absl_nullable turn, bool &begun,
                              absl::Status &ended) {
  ended = Make(turn, begun);
  return 0;
}

absl::Status RingDispatch::Make(Turn *absl_nullable turn, bool &begun) {
  RETURN_IF_ERROR(work_.end_check());
  begun = true;
  if (turn != nullptr) {
    turn->call();
    turn->made = true;
    forgets_first_ = handler_.ForgetsFirst();
    // The reply goes out while this thread goes on. `turn` may be gone then.
    Over over = turn->over;
    over->Set();
  }
  work_left_ = !stopping_ && handler_.AfterRequest();
  return work_.end_check();
}

co::Co<absl::Status> RingDispatch::Follow(RingWork::Watch &watch) {
  if (watch.fd == nullptr) co_return absl::OkStatus();
  // Nobody interrupts it.
  std::atomic<bool> interrupted = false;
  auto handle = [&] { watch.on_readable(); };
  while (true) {
    CO_RETURN_IF_ERROR(
        (co_await co::syscalls::poll_add(*watch.fd, POLLIN)).status());
    // None is given when the turns are over, and then so is this.
    if (!(co_await TakeTurn(handle, interrupted)).ok()) {
      co_return absl::OkStatus();
    }
  }
}

co::Co<absl::Status> RingDispatch::FollowAll() {
  auto &[first, second, third] = work_.watches;
  auto [one, two, three] =
      co_await co::WhenAll(Follow(first), Follow(second), Follow(third));
  one.Update(two);
  one.Update(three);
  co_return one;
}

co::Co<absl::Status> RingDispatch::FollowUntilOver() {
  absl::Status followed = co_await co::Cancellable(watching_, FollowAll());
  // That is the cancel of RunTurns, or of Work, which looks for it itself.
  co_return OkIfErrno(followed, ECANCELED);
}

co::Co<absl::Status> RingDispatch::WaitForStop() {
  absl::StatusOr<int16_t> waited =
      co_await co::syscalls::poll_add(work_.stop, POLLIN);
  // A cancel is RunTurns's or Work's, as in FollowUntilOver.
  if (!waited.ok()) co_return OkIfErrno(waited.status(), ECANCELED);
  stopping_ = true;
  if (turn_came_.has_value()) turn_came_->Set();
  co_return absl::OkStatus();
}

co::Co<absl::Status> RingDispatch::LetRepliesOut() {
  if (answering_ > 0) {
    all_answered_.emplace();
    CO_RETURN_IF_ERROR(co_await all_answered_->Wait());
  }
  // The thread of the ring gives the kernel all that was started, also what had
  // no room, before it looks at what the kernel has done (co::Ring::RunOnce).
  // fusewire starts each reply before that. So once the kernel has done one
  // more thing for this, it has the replies. An eventfd(2) can be written to at
  // once.
  //
  // That holds for one thread: of several, another one's ring may send a reply.
  co_return (co_await co::syscalls::poll_add(work_.stopped, POLLOUT)).status();
}

co::Co<absl::StatusOr<size_t>> RingDispatch::Answer(
    const DecodedRequest &request, std::span<char> out) {
  ++answering_;
  absl::Cleanup answered = [this] {
    --answering_;
    if (answering_ == 0 && all_answered_.has_value()) all_answered_->Set();
  };
  KeptReply reply;
  std::atomic<bool> interrupted = false;
  auto serve = [&] {
    interrupts_.Listen(&interrupted);
    handler_.Serve(request, reply);
    interrupts_.Listen(nullptr);
  };
  CO_RETURN_IF_ERROR(co_await TakeTurn(serve, interrupted));
  co_return reply.PutInto(out);
}

co::Co<absl::StatusOr<size_t>> RingDispatch::Serve(
    fusewire::SlotRequest &slot) {
  const absl::StatusOr<DecodedRequest> &request = slot.Decode();
  if (!request.ok()) {
    LOG_EVERY_N_SEC(ERROR, 60)
        << "A request that dcfs cannot read, opcode " << slot.header().opcode
        << ": " << request.status();
    co_return request.status();
  }
  co_return co_await Answer(*request, slot.reply_payload());
}

co::Co<absl::Status> RingDispatch::Forget(std::span<const ForgetOne> forgets) {
  DecodedRequest request = {
      .header = {.opcode = FUSE_BATCH_FORGET},
      .body = BatchForgetRequest{.forgets = {forgets.begin(), forgets.end()}}};
  KeptReply none;
  // Nobody asks: a FORGET has no caller.
  std::atomic<bool> interrupted = false;
  auto serve = [&] { handler_.Serve(request, none); };
  co_return co_await TakeTurn(serve, interrupted);
}

}  // namespace dcfs
