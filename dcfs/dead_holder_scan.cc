// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dead_holder_scan.h"

#include <memory>
#include <span>
#include <utility>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "dcfs/dead_holders.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {

DeadHolderScan::DeadHolderScan(std::span<const HeldMount> mounts,
                               const ProcReader &proc,
                               const FileDescriptor &done)
    : mounts_(mounts.begin(), mounts.end()), proc_(proc), done_(done) {}

absl::StatusOr<std::unique_ptr<DeadHolderScan>> DeadHolderScan::Create(
    std::span<const HeldMount> mounts, const ProcReader &proc,
    const FileDescriptor &done) {
  // The constructor is private.
  std::unique_ptr<DeadHolderScan> scan(new DeadHolderScan(mounts, proc, done));
  scan->body_ = [raw = scan.get()] { raw->Serve(); };
  // With every signal blocked: the daemon's SIGTERM must stay pending for
  // the serving thread's signalfd (SessionLoop::Run), never run libfuse's
  // handler here.
  ASSIGN_OR_RETURN(scan->thread_, syscalls::pthread_create(scan->body_),
                   _ << "starting the thread that looks for a dead dcfs "
                        "mount's writable opens");
  return scan;
}

DeadHolderScan::~DeadHolderScan() {
  if (!thread_.has_value()) return;  // pthread_create failed (Create)
  {
    absl::MutexLock lock(mu_);
    ending_ = true;
    changed_.SignalAll();
  }
  // pthread_join fails for a thread that is not joinable, already joined
  // or the caller itself (EINVAL, ESRCH, EDEADLK): this one was created
  // joinable, is joined only here, and never runs its own destructor.
  syscalls::pthread_join(*thread_).IgnoreError();
}

void DeadHolderScan::Start() {
  running_ = true;
  absl::MutexLock lock(mu_);
  wanted_ = true;
  changed_.SignalAll();
}

DeadHolderScan::Result DeadHolderScan::Finish() {
  running_ = false;
  absl::MutexLock lock(mu_);
  while (!ready_) changed_.Wait(&mu_);
  ready_ = false;
  // The counter is 1 while ready_ (Serve wrote it with the result, under
  // mu_), so the read neither blocks nor fails.
  syscalls::eventfd_read(done_).IgnoreError();
  return std::move(result_);
}

void DeadHolderScan::Serve() {
  while (true) {
    {
      absl::MutexLock lock(mu_);
      while (!wanted_ && !ending_) changed_.Wait(&mu_);
      // A scan asked for and then the end: nobody will take its result.
      if (ending_) return;
      wanted_ = false;
    }
    Result found = FindDeadHolders(proc_, mounts_);
    absl::MutexLock lock(mu_);
    result_ = std::move(found);
    ready_ = true;
    // The counter goes from 0 to 1: a write fails only past 2^64-2 or for
    // the value 2^64-1 (eventfd(2)).
    syscalls::eventfd_write(done_, 1).IgnoreError();
    changed_.SignalAll();
  }
}

}  // namespace dcfs
