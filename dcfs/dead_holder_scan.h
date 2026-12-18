// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEAD_HOLDER_SCAN_H_
#define DCFS_DEAD_HOLDER_SCAN_H_

// The adoption's rescans of /proc (FindDeadHolders, dcfs/dead_holders.h)
// on one helper thread, never the thread that serves requests (F1596;
// docs/design.md, "Access times"). Reading another process's /proc may
// wait for a kernel lock that the process holds while it waits for a
// reply from this daemon: an epoll's ep->mtx, held by EPOLL_CTL_ADD across
// the FUSE_POLL of a dcfs file (fs/eventpoll.c:ep_insert, ep_show_fdinfo);
// on Linux v7.2 the exec_update_lock that begin_new_exec held across a
// close-on-exec dcfs file's FUSE_FLUSH (fs/exec.c, until e780259b54e6),
// which the link read takes (fs/proc/base.c:call_proc_get_link, since
// 6255da28d4bb); rtnl_lock (drivers/net/tun.c:tun_chr_show_fdinfo). A scan
// on the serving thread then waits for itself. On this thread it waits
// while the serving thread answers the request the lock holder awaits.
//
// The thread touches nothing of dcfs but what it was given: the held
// mounts (its own copy), the ProcReader, the result slot and the eventfd
// `done`. What a result means is decided on the serving thread, against
// the state then (DirCacheFS::EndUnheld).
//
// One thread, one scan at a time: Start asks for a scan, `done` polls
// readable once its result is ready, Finish takes it. A caller that wants
// another scan while one runs waits for Finish and starts the next.

#include <pthread.h>

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "dcfs/dead_holders.h"
#include "dcfs/fd.h"

namespace dcfs {

class DeadHolderScan final {
 public:
  // What a scan finds: FindDeadHolders' answer.
  using Result = absl::StatusOr<std::vector<DeadHolder>>;

  // Starts the thread, which waits for Start. `proc` must outlive the
  // returned object and be safe to read from the thread while the caller
  // reads it too (ProcDir: const reads beneath one descriptor). `done` is
  // an eventfd (EFD_NONBLOCK) at 0 that only this object writes and reads,
  // and outlives it. The error of a failed pthread_create(3) (EAGAIN: no
  // thread to give).
  static absl::StatusOr<std::unique_ptr<DeadHolderScan>> Create(
      std::span<const HeldMount> mounts, const ProcReader &proc,
      const FileDescriptor &done);

  // Ends the thread and joins it: after the scan it runs, if one does, so
  // a scan waiting for a lock waits for it. The owner ends the FUSE
  // connection first (main.cc, AbortConnection), which fails every request
  // a lock holder waits for, so a lock held across one of this daemon's
  // requests is let go.
  ~DeadHolderScan();
  DeadHolderScan(const DeadHolderScan &) = delete;
  DeadHolderScan &operator=(const DeadHolderScan &) = delete;
  DeadHolderScan(DeadHolderScan &&) = delete;
  DeadHolderScan &operator=(DeadHolderScan &&) = delete;

  // `done` is readable (POLLIN) from the end of a started scan until
  // Finish. Whether a scan was started and not finished yet.
  bool running() const { return running_; }

  // Starts a scan of /proc. Only while !running().
  void Start();
  // The started scan's result (FindDeadHolders'), waiting for it if it has
  // not ended: at once once done() polls readable. Only while running().
  Result Finish();

 private:
  DeadHolderScan(std::span<const HeldMount> mounts, const ProcReader &proc,
                 const FileDescriptor &done);
  // The thread: scans each time Start asks, until the destructor ends it.
  void Serve();

  const absl::FixedArray<HeldMount> mounts_;
  const ProcReader &proc_;
  // Its counter is 1 while `ready_` and 0 otherwise: both change under
  // `mu_` together.
  const FileDescriptor &done_;
  // The serving thread's own: a scan was started and not finished.
  bool running_ = false;

  absl::Mutex mu_;
  absl::CondVar changed_;
  bool wanted_ ABSL_GUARDED_BY(mu_) = false;
  bool ending_ ABSL_GUARDED_BY(mu_) = false;
  // The last scan's result, which Finish takes while `ready_`.
  bool ready_ ABSL_GUARDED_BY(mu_) = false;
  Result result_ ABSL_GUARDED_BY(mu_);

  // What the thread runs (Serve), which lives until the join, and the
  // thread, once pthread_create has made it.
  absl::AnyInvocable<void()> body_;
  std::optional<pthread_t> thread_;
};

}  // namespace dcfs

#endif  // DCFS_DEAD_HOLDER_SCAN_H_
