// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The controller side of User-Mode Linux's external time-travel protocol
// (`time-travel=ext:SOCKET`) for one guest, in message mode (row F1540).
// The guest's clock moves only when this controller grants a RUN, so a run is
// a function of its inputs, never of the host's speed. Protocol:
// include/uapi/linux/um_timetravel.h; guest: arch/um/kernel/time.c (Linux
// v6.18.0): time_travel_ext_req checks the ACK's seq,
// time_travel_handle_message ACKs a RUN, and a RUN or GET time below the
// guest's own panics it. No shared memory, no FREE_UNTIL: the guest asks for
// every step.
#ifndef TEST_QEMU_TIME_TRAVEL_CONTROLLER_H_
#define TEST_QEMU_TIME_TRAVEL_CONTROLLER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "absl/container/btree_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/time_travel_trace.h"

namespace dcfs {

// The controller's end of the guest's socket. A real one wraps the connected
// Unix socket; the unit test's is a script.
class TimeTravelLink {
 public:
  TimeTravelLink() = default;
  TimeTravelLink(const TimeTravelLink &) = delete;
  TimeTravelLink &operator=(const TimeTravelLink &) = delete;
  TimeTravelLink(TimeTravelLink &&) = delete;
  TimeTravelLink &operator=(TimeTravelLink &&) = delete;
  virtual ~TimeTravelLink() = default;

  // The next message of the guest; an error status once the guest has closed
  // the socket (the guest panics on a broken link, so it never closes it by
  // choice).
  virtual absl::StatusOr<TimeTravelMessage> Receive() = 0;

  virtual absl::Status Send(const TimeTravelMessage &message) = 0;

  // Sends the ACK of START: `ack`, and with it two descriptors (the order of
  // enum um_timetravel_shared_mem_fds): a memfd holding `shared_page` and a
  // log fd. The guest reads the memfd as a struct um_timetravel_schedshm.
  virtual absl::Status SendStartAck(const TimeTravelMessage &ack,
                                    std::span<const std::byte> shared_page) = 0;
};

class TimeTravelController {
 public:
  // A completion the calendar holds: it runs when virtual time reaches its
  // time, with Now() at that time. It may Schedule more.
  using Completion = absl::AnyInvocable<absl::Status()>;

  // `time_of_day_ns` is what GET_TOD answers: a fixed epoch, so a date in
  // the guest is a function of the inputs too. InvalidArgument for a null
  // `link`.
  static absl::StatusOr<std::unique_ptr<TimeTravelController>> Create(
      std::unique_ptr<TimeTravelLink> link, std::uint64_t time_of_day_ns);

  // Virtual nanoseconds: the time the guest was last granted or reported.
  std::uint64_t now() const { return now_; }

  // Queues `completion` at virtual `time`. Completions at the same time run
  // in the order they were queued. InvalidArgument for a time before now():
  // time never goes backwards.
  absl::Status Schedule(std::uint64_t time, Completion completion);

  // Whether a completion is queued or the guest is held: I/O the guest
  // started that has not finished, so that the guest closing its sockets now
  // is a loss of it, not an exit.
  bool HasPending() const { return holds_ > 0 || !calendar_.empty(); }

  // A completion that wakes the guest (a VRING_CALL) calls Hold(). The guest
  // then answers with GET and a new REQUEST (time_travel_add_irq_event in
  // arch/um/kernel/time.c), which Run() serves while held: no RUN is sent
  // and no later completion runs until Release(), which the device calls once
  // it has the guest's reply to the call. Holds count.
  void Hold() { ++holds_; }

  // FailedPrecondition when nothing is held. Otherwise it resumes, so it may
  // send the RUN.
  //
  // Hold and Release run on the thread of Run(): Hold from a completion,
  // Release from the link's Receive while it waits on the device. The real
  // link watches the device's fd beside the time-travel socket and, when the
  // device has the guest's reply, calls Release and returns a failure of it
  // from Receive. Nothing here is thread-safe.
  absl::Status Release();

  // Serves the guest until the link ends or a message breaks the protocol;
  // the status says which. It never returns OK: a guest that stops closes
  // the socket, which is an error here (the caller decides it is expected).
  absl::Status Run();

  // Called with now() and the number of messages handled so far after each
  // guest message and each message sent (a RUN grant moves time), so that a
  // watcher outside can tell a guest that steps from one that is stuck
  // (F4021). Null: none.
  void SetProgressHook(
      absl::AnyInvocable<void(std::uint64_t now, std::uint64_t messages)>
          hook) {
    progress_hook_ = std::move(hook);
  }

  // The last kTimeTravelTraceMessages messages in both directions, for the
  // report of a host that is killed while the guest hangs. It decides no
  // verdict.
  const TimeTravelTrace &trace() const { return trace_; }

  // What the controller waits for, in words: "waiting for a guest message",
  // "waiting for the guest's ACK of RUN seq N", or "holding a WAIT (request T
  // ns, holds=H)" while a completion's hold keeps the RUN back.
  std::string DescribeState() const;

 private:
  TimeTravelController(std::unique_ptr<TimeTravelLink> link,
                       std::uint64_t time_of_day_ns);

  absl::Status Handle(const TimeTravelMessage &message);
  absl::Status Ack(const TimeTravelMessage &message, std::uint64_t time);
  // Runs the completions due before the guest's request, then grants the
  // request, while the guest waits.
  absl::Status Advance();
  absl::Status Grant(std::uint64_t time);
  // Notes the message in the trace, then sends it: a send that blocks or
  // fails is already in the report.
  absl::Status Send(const TimeTravelMessage &message);

  void NoteProgress() {
    if (progress_hook_) progress_hook_(now_, messages_);
  }

  std::unique_ptr<TimeTravelLink> link_;
  TimeTravelTrace trace_;
  absl::AnyInvocable<void(std::uint64_t, std::uint64_t)> progress_hook_;
  std::uint64_t messages_ = 0;
  std::uint64_t time_of_day_ns_;
  std::uint64_t now_ = 0;
  bool started_ = false;
  bool waiting_ = false;
  int holds_ = 0;
  std::optional<std::uint64_t> request_;
  std::uint32_t next_seq_ = 1;
  // The seq of the RUN whose ACK is the next thing to read.
  std::optional<std::uint32_t> run_ack_seq_;
  // Equal keys stay in insertion order: btree_multimap inserts after them.
  absl::btree_multimap<std::uint64_t, Completion> calendar_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_TIME_TRAVEL_CONTROLLER_H_
