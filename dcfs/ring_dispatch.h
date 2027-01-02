// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_RING_DISPATCH_H_
#define DCFS_RING_DISPATCH_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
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
  RingDispatch(RequestHandler &handler, RingInterrupts &interrupts)
      : handler_(handler),
        interrupts_(interrupts),
        forgets_first_(handler.ForgetsFirst()) {}

  co::Co<absl::StatusOr<size_t>> Serve(fusewire::SlotRequest &slot) override;
  co::Co<absl::Status> Forget(std::span<const ForgetOne> forgets) override;
  // As the handler said at the end of its last turn, since it may be in one
  // now. That is late for no request: the kernel forgets a file that a turn
  // made the handler wait for only after that turn's reply.
  bool ForgetsFirst(const fusewire::SlotRequest & /*slot*/) const override {
    return forgets_first_;
  }
  // Makes the turns, until it is cancelled: the connection has ended then. A
  // request whose turn has not begun gets ECONNABORTED, as the kernel answers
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
  // What Work does until it ends.
  co::Co<absl::Status> MakeTurns();
  // On a thread of the pool: makes `turn`, if there is one, and then what the
  // handler has to do after it.
  void Make(Turn *absl_nullable turn);

  RequestHandler &handler_;
  RingInterrupts &interrupts_;
  // Those that have not begun, the oldest first.
  std::deque<Turn *absl_nonnull> turns_;
  // Set by the next turn that comes, while MakeTurns waits for one.
  std::optional<co::Event> turn_came_;
  // Whether the handler has more to do after the last turn. Written in a turn.
  bool work_left_ = false;
  enum class State { kBefore, kTurns, kOver };
  // Of Work.
  State state_ = State::kBefore;
  std::atomic<bool> forgets_first_;
};

}  // namespace dcfs

#endif  // DCFS_RING_DISPATCH_H_
