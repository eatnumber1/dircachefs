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
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "absl/synchronization/notification.h"
#include "absl/time/time.h"
#include "bedrock/termination_signals.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"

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
  // The requests begun are all ended and the daemon has no work left, whatever
  // opens are held.
  void AwaitQuiet() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    mutex_.Await(absl::Condition(
        +[](const State *absl_nonnull state) {
          return state->idle_at == state->begun;
        },
        &state_));
  }
  // What the serving thread has done, for a log line.
  std::string Snapshot() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return absl::StrCat("begun=", state_.begun, " idle_at=", state_.idle_at,
                        " opened=", state_.opened,
                        " released=", state_.released,
                        " lookups=", state_.lookups);
  }
  // The opens granted and not released, as of now.
  uint64_t Outstanding() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return state_.opened - state_.released;
  }
  // Quiet, with exactly `held` opens not released: the test holds those.
  void AwaitIdleHolding(uint64_t held) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    auto done = [this, held]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
      return state_.idle_at == state_.begun &&
             state_.opened - state_.released == held;
    };
    mutex_.Await(absl::Condition(&done));
  }
  // The inodes the kernel holds a lookup of, as the last request left it.
  size_t Lookups() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return state_.lookups;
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

// What a job for the serving thread does, and says.
using BetweenJob =
    absl::AnyInvocable<absl::Status(Context &, const Bookkeeping &)>;

// A job for the serving thread, which runs it between two requests: before the
// next one it begins, on the daemon's own Context.
class BetweenJobs {
 public:
  // Sets `job` to run, once.
  void Post(BetweenJob job) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    job_ = std::move(job);
    done_ = false;
  }
  // Takes the job back if the serving thread has not taken it: true then, and
  // no job runs.
  bool Withdraw() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    if (!job_) return false;
    job_ = nullptr;
    done_ = true;
    return true;
  }
  // The serving thread, at the begin of a request: runs the job if there is
  // one.
  void RunIfPosted(Context &ctx, const Bookkeeping &fs)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    BetweenJob job;
    {
      absl::MutexLock lock(mutex_);
      job = std::move(job_);
      job_ = nullptr;
    }
    if (!job) return;
    absl::Status result = std::move(job)(ctx, fs);
    absl::MutexLock lock(mutex_);
    result_ = std::move(result);
    done_ = true;
  }
  // Waits for the job, and returns what it said.
  absl::Status AwaitDone() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    mutex_.Await(absl::Condition(&done_));
    return result_;
  }

 private:
  absl::Mutex mutex_;
  BetweenJob job_ ABSL_GUARDED_BY(mutex_);
  absl::Status result_ ABSL_GUARDED_BY(mutex_);
  bool done_ ABSL_GUARDED_BY(mutex_) = true;
};

class InProcessMount {
 public:
  // Mounts `source` at the directory `mountpoint`, with a new cache at
  // `cache_db`.
  static absl::StatusOr<std::unique_ptr<InProcessMount>> Start(
      const std::string &source, std::string mountpoint, std::string cache_db);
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

  // The progress of the serving thread, as AwaitIdle waits on it, for a test
  // that holds files open: see ServedProgress.
  ServedProgress &progress() { return progress_; }

  // Runs `job` on the serving thread, on the daemon's own Context and
  // Bookkeeping, before the next request it begins, and returns what it said
  // once it has run (or why the request could not be made, with the job not
  // run). The request is a statfs of the mount, which the kernel never answers
  // itself, so the job is run by an event of the daemon, not by a time. The
  // test must have no request in flight (AwaitIdle, or AwaitIdleHolding).
  absl::Status Between(BetweenJob job);

  // The daemon's clock (Context::now) set `ahead` past the file clock's, from
  // the next request on, and set back. With it ahead, the rows a sync point is
  // to find old enough are: the point the timer brings (DirCacheFS::
  // RunDueSyncPoint, after every request) then begins at the next request, and
  // goes on, a step after each, with no wait and no timer; the change that
  // proves its commit is one the test makes. Each call is a Between: no
  // request may be in flight. Set back, the clock is the file clock again, so
  // what the daemon stamps is the time of the machine.
  absl::Status AdvanceClock(absl::Duration ahead);
  absl::Status RestoreClock();

  // Ends the thread as a kill ends the daemon: after a request, with none of
  // what a stop does. The mount stays, dead, for the test to unmount. No
  // request may be in flight (Between).
  absl::Status Die();

  // Unmounts, waits for the thread, and says how its loop ended.
  absl::Status Stop();

 private:
  explicit InProcessMount(std::string mountpoint)
      : mountpoint_(std::move(mountpoint)) {}

  ServedProgress progress_;
  BetweenJobs jobs_;
  TerminationFlag dies_;  // set by Die alone: no handler sets it
  std::string mountpoint_;
  absl::Notification up_;  // mounted, or ended without
  bool mounted_ = false;   // the thread's, read once `up_` is notified
  absl::Status served_;    // the thread's, read once it has ended
  std::thread thread_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_IN_PROCESS_MOUNT_H_
