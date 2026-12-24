// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DIRTY_AGES_H_
#define DCFS_DIRTY_AGES_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include "absl/time/time.h"

namespace dcfs {

// How old the dirty table's rows are (docs/plan/notes/
// sync-timer-design-2026-12-23.md, "How old a row is"): pairs of a time and
// the table's clock then (Context::dirty.seq). A row with a seq at most a
// pair's was there at its time. For cost only: which rows a sync point tries
// when, never which may be cleared, so a clock that is set makes a sync late or
// early, no more. Not thread-safe.
class DirtyAges {
 public:
  // Notes that the clock is at `seq` at `now`, of rows that are to be `wait`
  // old. Keeps few pairs whatever `wait` is: a row may so be taken for up to
  // an eighth of `wait` younger than it is.
  void Note(absl::Time now, uint64_t seq, absl::Duration wait);

  // The largest seq whose rows were all there `wait` before `now`; 0, which no
  // row has, if none is known to be.
  uint64_t OldEnough(absl::Time now, absl::Duration wait) const;

  // The first time at which a row with `seq` is known to have been there;
  // nullopt if none is.
  std::optional<absl::Time> FirstSeen(uint64_t seq) const;

  size_t size() const { return pairs_.size(); }

 private:
  struct Pair {
    absl::Time at;
    uint64_t seq = 0;
  };
  // Oldest first.
  std::deque<Pair> pairs_;
};

}  // namespace dcfs

#endif  // DCFS_DIRTY_AGES_H_
