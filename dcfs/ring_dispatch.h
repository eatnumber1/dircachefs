// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_RING_DISPATCH_H_
#define DCFS_RING_DISPATCH_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "fusewire/ring_slot.h"
#include "ringwork/co.h"
#include "ringwork/event.h"

namespace dcfs {

// What a handler is told of the signals of the program it serves, on the ring.
// The thread of the ring writes that down while the handler runs on another.
class RingInterrupts final : public Interrupts {
 public:
  // `proc` tells of the callers' signals, and outlives this.
  explicit RingInterrupts(const ProcDir &proc) : proc_(proc) {}

  void Begin(uint64_t unique, uint32_t caller) override;
  void End() override;
  bool Interrupted() override;
  bool Killed() override;

  // From here on, `interrupted` says whether the request being served was
  // interrupted; null between requests. In a turn of RingDispatch.
  void Listen(const std::atomic<bool> *absl_nullable interrupted) {
    interrupted_ = interrupted;
  }

 private:
  const ProcDir &proc_;
  // Both only in a turn.
  const std::atomic<bool> *absl_nullable interrupted_ = nullptr;
  // The callers, innermost last (Interrupts::Begin).
  std::vector<uint32_t> callers_;
};

// What RingDispatch does beside the requests. What it refers to outlives it.
struct RingWork {
  // Calls `on_readable` in a turn when `fd` is readable, which has to make it
  // unreadable again. None without `fd`.
  struct Watch {
    const FileDescriptor *absl_nullable fd = nullptr;
    absl::AnyInvocable<void()> on_readable;
  };
  // The sync timer, the ends of earlier runs' connections, and the kernel's
  // writeback settings.
  static constexpr size_t kWatches = 3;
  std::array<Watch, kWatches> watches;

  // Why nothing more may be served, if so. Asked before and after each turn, in
  // it: an error ends the connection.
  absl::AnyInvocable<absl::Status()> end_check;

  // Readable once dcfs has to stop. This does not read it.
  const FileDescriptor &stop;
  // An eventfd(2), which is written once it has: no turn runs, and every reply
  // is with the kernel. For fusewire::Connection::Serve.
  const FileDescriptor &stopped;
};

// Has a RequestHandler, which blocks and serves one request at a time, answer
// what comes over a ring of one thread. Each call of it is a turn: Work has a
// thread of the pool make it, in the order of the requests. So the thread of
// the ring, where all else here runs, hears the kernel's INTERRUPT of a request
// whose handler runs. That ends no request by itself, as any signal of the
// program brings one (docs/design.md, "Cancellation"): the handler asks
// RingInterrupts at its interruption points.
//
// A turn goes on with RequestHandler::AfterRequest when the reply is on its
// way, and the next one waits for that, as with SessionLoop.
class RingDispatch final : public fusewire::RequestServer {
 public:
  // Both outlive this. `interrupts` is also what `handler` asks.
  RingDispatch(RequestHandler &handler, RingInterrupts &interrupts,
               RingWork work)
      : handler_(handler),
        interrupts_(interrupts),
        work_(std::move(work)),
        forgets_first_(handler.ForgetsFirst()) {}

  co::Co<absl::StatusOr<size_t>> Serve(fusewire::SlotRequest &slot) override;
  co::Co<absl::Status> Forget(std::span<const ForgetOne> forgets) override;
  // As the handler said at the end of its last turn, since it may be in one
  // now. That is late for no request: the kernel forgets a file that a turn
  // made the handler wait for only after that turn's reply.
  bool ForgetsFirst(const fusewire::SlotRequest & /*slot*/) const override {
    return forgets_first_;
  }
  // Makes the turns until the connection ends. That is also what an error of it
  // leads to, or of RingWork::end_check, and it ends well once dcfs has to
  // stop. Then the turn that runs ends whole, and its reply goes out before the
  // connection ends: no program hears of a change that was made that it failed.
  // A request whose turn has not begun gets ECONNABORTED, as the kernel answers
  // it itself when a connection ends.
  co::Co<absl::Status> Work() override;

  // Serves `request` and puts the reply over `out`, which may be the memory
  // that `request` points to. Gives its size, or an error with the errno.
  co::Co<absl::StatusOr<size_t>> Answer(const DecodedRequest &request,
                                        std::span<char> out);

 private:
  // Says that a turn is over. Shared, because the one that waits for it may go
  // on, and its frame end, before the Set of the pool's thread has returned.
  using Over = std::shared_ptr<co::Event>;
  // A call of the handler. Who waits for it owns it.
  struct Turn {
    absl::FunctionRef<void()> call;
    // Whether `call` was made. Read once `over` is set.
    bool made = false;
    // Shared: the thread that sets it may outlast the turn (Over).
    absl_nonnull Over over = std::make_shared<co::Event>();
  };

  // Has Work make `call`, after those before it. Sets `interrupted` if the
  // request is cancelled meanwhile, and waits all the same. An error means that
  // `call` was not made.
  co::Co<absl::Status> TakeTurn(absl::FunctionRef<void()> call,
                                std::atomic<bool> &interrupted);
  // What Work does until it ends. Lets no turn begin after that.
  co::Co<absl::Status> RunTurns();
  // Until it is cancelled, a turn must not be followed by another, or dcfs has
  // to stop.
  co::Co<absl::Status> MakeTurns();
  // On a thread of the pool: makes `turn`, if there is one, and then what the
  // handler has to do after it. Gives what end_check said last. Sets `begun`
  // unless that forbade the turn.
  absl::Status Make(Turn *absl_nullable turn, bool &begun);
  // The same as co::Blocking can call it: 0, and the status in `ended`.
  int MakeForPool(Turn *absl_nullable turn, bool &begun, absl::Status &ended);
  // Have `watch`, and all of them, take a turn whenever its descriptor is
  // readable.
  co::Co<absl::Status> Follow(RingWork::Watch &watch);
  co::Co<absl::Status> FollowAll();
  co::Co<absl::Status> FollowUntilOver();
  // Has the turns end once dcfs has to stop.
  co::Co<absl::Status> WaitForStop();
  // Waits until the kernel has the reply of every request that had a turn.
  co::Co<absl::Status> LetRepliesOut();

  RequestHandler &handler_;
  RingInterrupts &interrupts_;
  RingWork work_;
  // Those that have not begun, the oldest first.
  std::deque<Turn *absl_nonnull> turns_;
  // Set by the next turn that comes, while MakeTurns waits for one.
  std::optional<co::Event> turn_came_;
  // Whether the handler has more to do after the last turn. Written in a turn.
  bool work_left_ = false;
  enum class State { kBefore, kTurns, kOver };
  // Of Work.
  State state_ = State::kBefore;
  // Ends the watches after the last turn.
  co::CancelSource watching_;
  // Whether dcfs has to stop. Also read in a turn, which then leaves the
  // handler's own work: a stop waits for no disk (docs/design.md, "Shutdown").
  std::atomic<bool> stopping_ = false;
  // How many requests are between their arrival and the end of Answer.
  size_t answering_ = 0;
  // Set when that is none, once LetRepliesOut waits for it.
  std::optional<co::Event> all_answered_;
  std::atomic<bool> forgets_first_;
};

}  // namespace dcfs

#endif  // DCFS_RING_DISPATCH_H_
