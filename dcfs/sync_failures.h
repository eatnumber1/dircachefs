// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYNC_FAILURES_H_
#define DCFS_SYNC_FAILURES_H_

#include <optional>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/not_held.h"

namespace dcfs {

// Clang needs it for the `!mutex_` of an annotation.
using bedrock::operator!;

// What the lines about failed sync points go by, of the periodic points and of
// a program's. Requests may end two at once. Its mutex is held for a few
// assignments: never while a line is written, or while the cache or the source
// is asked.
class SyncFailures {
 public:
  // What a line has to say.
  struct Line {
    // When the last sync point that ran a syncfs succeeded, if one has.
    std::optional<absl::Time> last_good;
  };

  // A sync point failed at `now` with `err`: the line to write, if it may be.
  // The first failure after a success, or of the run, is written, and one whose
  // errno differs from the last line's: that is a new cause (a write error that
  // then makes the filesystem go read-only: fault_shutdown_test's read-only
  // case). A later one is at most once a minute, so that a backing that cannot
  // be made durable logs a line a minute, not one a period (row F150). A clock
  // that was set back since the last line allows one at once, rather than none
  // until it catches up. A clock decides log volume here, never what is synced.
  // Of those that fail at once in the same way, one gets a line.
  std::optional<Line> Failed(absl::Time now, int err)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);
  // One succeeded at `now`.
  void Succeeded(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);

 private:
  absl::Mutex mutex_;
  std::optional<absl::Time> last_good_ ABSL_GUARDED_BY(mutex_);
  // When the last line was written, and the errno in it; none yet at first.
  absl::Time last_line_ ABSL_GUARDED_BY(mutex_) = absl::InfinitePast();
  int last_errno_ ABSL_GUARDED_BY(mutex_) = 0;
  // Whether the last sync point that ran failed.
  bool last_failed_ ABSL_GUARDED_BY(mutex_) = false;
};

}  // namespace dcfs

#endif  // DCFS_SYNC_FAILURES_H_
