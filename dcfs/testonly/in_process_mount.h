// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_IN_PROCESS_MOUNT_H_
#define DCFS_TESTONLY_IN_PROCESS_MOUNT_H_

// A dcfs mount that a thread of the test serves, of a SOURCE that the daemon
// refuses for now: NFS. It is the daemon's start and session loop (main.cc)
// without what concerns the daemon: its lock files, signals and clean stop.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "absl/synchronization/notification.h"

namespace dcfs {

// clang's -Wthread-safety-negative reads `!mutex_` in an annotation through an
// operator! that answers the mutex itself, which absl::Mutex lacks (clang's
// thread safety analysis documentation, "Negative capabilities").
inline const absl::Mutex &operator!(const absl::Mutex &mutex) {
  // The analysis wants the mutex itself back, not a copy.
  // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter)
  return mutex;
}

// What the serving thread has done, for the test to wait on: the requests
// begun (every one, FORGET included), the value of that count at the last time
// the daemon had no work left after a request, the opens it granted and the
// releases it has done, and the number of inodes the kernel holds a lookup of
// as the last request left it.
class ServedProgress {
 public:
  void Begun() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    ++state_.begun;
  }
  void Ended(size_t lookups) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    state_.lookups = lookups;
  }
  void Opened() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    ++state_.opened;
  }
  void Released() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    ++state_.released;
  }
  void Worked(bool more) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    if (!more) state_.idle_at = state_.begun;
  }
  void AwaitNoLookups() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    mutex_.Await(absl::Condition(
        +[](const State *absl_nonnull state) { return state->lookups == 0; },
        &state_));
  }
  void AwaitIdle() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    mutex_.Await(absl::Condition(
        +[](const State *absl_nonnull state) {
          return state->idle_at == state->begun &&
                 state->opened == state->released;
        },
        &state_));
  }

 private:
  struct State {
    uint64_t begun = 0;
    uint64_t idle_at = 0;
    uint64_t opened = 0;
    uint64_t released = 0;
    size_t lookups = std::numeric_limits<size_t>::max();
  };
  absl::Mutex mutex_;
  State state_ ABSL_GUARDED_BY(mutex_);
};

class InProcessMount {
 public:
  // Mounts `source` at the directory `mountpoint`, with a new cache at
  // `cache_db`.
  static absl::StatusOr<std::unique_ptr<InProcessMount>> Start(
      std::string source, std::string mountpoint, std::string cache_db);
  ~InProcessMount();
  InProcessMount(const InProcessMount &) = delete;
  InProcessMount &operator=(const InProcessMount &) = delete;
  InProcessMount(InProcessMount &&) = delete;
  InProcessMount &operator=(InProcessMount &&) = delete;

  // Returns once the serving thread has ended a request (FORGET and
  // BATCH_FORGET included) after which the kernel holds no lookup of any inode
  // of the mount: the end of a forget is the serving thread's own event, which
  // the kernel's order of forgets and requests (fs/fuse/dev.c:
  // fuse_dev_do_read serves 16 forgets, then lets a request through) cannot
  // make a request of the test stand for. Call it after the test has made the
  // kernel drop its inodes (drop_caches 3).
  void AwaitNoLookups() { progress_.AwaitNoLookups(); }

  // Returns once every request the serving thread has begun is ended, the
  // daemon's own work after it (a sync point goes on between requests) has
  // nothing left, and every open it granted has been released: the end of a
  // window's work is the serving thread's event, not a request of the test's,
  // which a sync point's later steps outlast and which a RELEASE the kernel
  // still holds in its background queue (fs/fuse/dev.c, fuse_request_
  // queue_background: at most max_background are in flight) may overtake. The
  // test has closed what it opened when it calls this.
  void AwaitIdle() { progress_.AwaitIdle(); }

  // Unmounts, waits for the thread, and says how its loop ended.
  absl::Status Stop();

 private:
  explicit InProcessMount(std::string mountpoint)
      : mountpoint_(std::move(mountpoint)) {}

  ServedProgress progress_;
  std::string mountpoint_;
  absl::Notification up_;  // mounted, or ended without
  bool mounted_ = false;   // the thread's, read once `up_` is notified
  absl::Status served_;    // the thread's, read once it has ended
  std::thread thread_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_IN_PROCESS_MOUNT_H_
