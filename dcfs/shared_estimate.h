// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SHARED_ESTIMATE_H_
#define DCFS_SHARED_ESTIMATE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/not_held.h"
#include "bedrock/sharded.h"
#include "dcfs/spinup_estimate.h"

namespace dcfs {

// Clang needs it for the `!mutex_` of an annotation.
using bedrock::operator!;

// The count of the answers and the estimate of the spin-ups, if there is one,
// for requests that are answered at once. An answer writes only what its CPU
// has for itself, where it finds when the disks' counters were last read; and
// the first after a look a note for the next one. The estimate has a mutex,
// which who has read the counters takes, and a report: for arithmetic alone.
class SharedEstimate {
 public:
  struct Totals {
    int64_t from_cache = 0;
    int64_t passed_on = 0;
    // Until the time of the report; nullopt if there is no estimate.
    std::optional<SpinupEstimate::Rows> spinups;
  };

  // From `now` on there is an estimate, and the disks are awake then.
  void Start(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);
  // There is none from now on.
  void Stop() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);
  bool Runs() const { return runs_.load(std::memory_order_relaxed); }

  // The disks' counters were read at `now`. `used_since`: when they were read
  // before, if the disks were used in between.
  void Looked(std::optional<absl::Time> used_since, absl::Time now)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);
  // When that was last, for a caller on `cpu`: no later, and less than
  // kToldWithin earlier. Each CPU's part has it, so a look goes through all of
  // them only when it must: for more exact times each request that calls the
  // source would pay for that.
  absl::Time LastLook(size_t cpu);
  // chosen: half of the second after which the daemon looks again
  // (spinup_monitor.cc).
  static constexpr absl::Duration kToldWithin = absl::Milliseconds(500);

  // A request was answered, `from_cache` or not. `spared`: at what time, if the
  // disks would have been needed for it. `cpu`: the caller's. Another number
  // costs time alone, as two threads on one CPU do.
  //
  // The estimate is told at the next look or report: of the first such answer
  // since the one before and of the last. Those between change nothing in it
  // if all came within the shortest of kSpindownTimes
  // (SpinupEstimateTest.AnswersBetweenTwoOthersChangeNothing).
  void Answered(size_t cpu, bool from_cache, std::optional<absl::Time> spared);

  // Of answers that are counted meanwhile, some are in it.
  Totals Report(absl::Time now) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_);

 private:
  struct Span {
    absl::Time first;
    absl::Time last;
  };
  struct Answers {
    int64_t from_cache = 0;
    int64_t passed_on = 0;
    // Of those that the estimate is to be told of.
    std::optional<Span> spared;
    absl::Time last_look;
  };

  static void Widen(std::optional<Span> &span, const Span &by);
  // What all CPUs have noted: the counts from the start, and the times since
  // the last call. And tells all of them that the last look was at
  // `last_look`. Under the mutex, so that who takes the times tells of them
  // before another tells of what came later.
  Answers Take(absl::Time last_look) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  // Whether the CPUs' parts are to have the time of a look at `now`.
  bool LookIsToBeTold(absl::Time now) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  static void Tell(const Span &spared, SpinupEstimate &estimate);

  // By CPU. An answer takes no other mutex.
  bedrock::Sharded<Answers> answers_;
  // Whether an answer has noted a time since a look last took this down: if
  // not, a look finds nothing in the CPUs' parts.
  //
  // No time is lost. The answer notes its time and reads this, or sets it, in
  // one hold of its CPU's mutex; the look takes this down and then takes each
  // of those mutexes. If the look has the CPU's after the answer, it finds the
  // time. If it has it before, the answer comes after the look took this down,
  // by way of that mutex: it finds it down, and sets it for the next look. So
  // the mutexes do the ordering, and each access is relaxed.
  std::atomic<bool> noted_ = false;
  absl::Mutex mutex_;
  std::optional<SpinupEstimate> estimate_ ABSL_GUARDED_BY(mutex_);
  // The last_look of every CPU's part.
  absl::Time told_look_ ABSL_GUARDED_BY(mutex_);
  // Whether there is one, for who does not take the mutex.
  std::atomic<bool> runs_ = false;
};

}  // namespace dcfs

#endif  // DCFS_SHARED_ESTIMATE_H_
