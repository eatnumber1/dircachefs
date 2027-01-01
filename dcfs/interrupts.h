// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#ifndef DCFS_INTERRUPTS_H_
#define DCFS_INTERRUPTS_H_

// FUSE_INTERRUPT (docs/design.md, "Cancellation"): where a request being
// served learns that its caller was interrupted. The kernel sends
// FUSE_INTERRUPT for a request whose caller got a signal and keeps waiting
// for the reply (even a SIGKILLed caller waits for one: fs/fuse/dev.c,
// request_wait_answer), so a request dcfs abandons must still be replied:
// EINTR. dcfs serves one request at a time and looks only at interruption
// points (dcfs/interruption_point.h), each just before a backing syscall;
// a syscall already blocked in the kernel (a disk spinning up, a hung
// network mount, syncfs) cannot be interrupted until the coroutine and
// io_uring rewrite.
//
// Production: SessionLoop (dcfs/session_loop.h), which drains /dev/fuse at
// an interruption point and keeps which requests an INTERRUPT named. Tests:
// a fake.
// Pinned: KernelFactsFuseInterruptTest.ASignalQueuesAnInterruptOfTheRequest
// Pinned: KernelFactsFuseInterruptTest.WhichSignalsQueueAnInterrupt

#include <cstdint>

#include "absl/base/no_destructor.h"

namespace dcfs {

class Interrupts {
 public:
  Interrupts() = default;
  Interrupts(const Interrupts &) = delete;
  Interrupts &operator=(const Interrupts &) = delete;
  Interrupts(Interrupts &&) = delete;
  Interrupts &operator=(Interrupts &&) = delete;
  virtual ~Interrupts();

  // The FUSE request of unique `unique`, which thread `caller` sent (0: one
  // that dcfs cannot see), begins and ends being served (fuse_dispatch.cc's
  // Serve). They nest only in the forged-request
  // harness, which runs requests inside other requests' syscalls.
  virtual void Begin(uint64_t /*unique*/, uint32_t /*caller*/) {}
  virtual void End() {}

  // Whether the request being served was interrupted. Only interruption
  // points ask.
  virtual bool Interrupted() { return false; }

  // Whether it was, by a signal that ends the caller's program. False if that
  // cannot be told.
  virtual bool Killed() { return false; }
};

// Never interrupted: what a Context starts with. Stateless.
inline Interrupts &NoInterrupts() {
  static absl::NoDestructor<Interrupts> none;
  return *none;
}

}  // namespace dcfs

#endif  // DCFS_INTERRUPTS_H_
