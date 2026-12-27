// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SPINUP_ESTIMATE_H_
#define DCFS_SPINUP_ESTIMATE_H_

// How many spin-ups of the source's disks dcfs avoids (docs/design.md, "The
// spin-ups dcfs avoids"): two histories of the same disks, by the times at
// which they are used. With dcfs they are used when they do I/O; without it
// also when the cache answers a request that would have needed them. A use
// after a quiet time longer than the disks' spin-down time is a spin-up, and
// they sleep from that time on until the use.
//
// The spin-down time is the drive's or a tool's, which dcfs does not know, so
// each history is kept for each of kSpindownTimes. Arithmetic alone: no clock,
// no system call, no request. Not thread-safe.

#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/strings/str_format.h"
#include "absl/time/time.h"

namespace dcfs {

// chosen: from the shortest that drives are set to, to an hour.
inline constexpr std::array kSpindownTimes = {
    absl::Minutes(5), absl::Minutes(10), absl::Minutes(20), absl::Minutes(30),
    absl::Minutes(60)};

class SpinupEstimate {
 public:
  // What disks that spin down after one of kSpindownTimes did.
  struct Disks {
    int64_t spinups = 0;
    absl::Duration asleep;

    friend bool operator==(const Disks &, const Disks &) = default;
    template <typename Sink>
    friend void AbslStringify(Sink &sink, const Disks &disks) {
      absl::Format(&sink, "%d spin-ups, %v asleep", disks.spinups,
                   disks.asleep);
    }
  };
  struct Row {
    absl::Duration spindown;
    Disks without_dcfs;
    Disks with_dcfs;
    // The quiet times left out, awake in both histories: the disks were used
    // in each, at a time that is not known.
    int64_t left_out = 0;

    friend bool operator==(const Row &, const Row &) = default;
  };
  using Rows = std::array<Row, kSpindownTimes.size()>;

  // The disks are awake at `start`.
  explicit SpinupEstimate(absl::Time start);

  // The disks did I/O after `quiet_until`, at the latest at `at`: none is known
  // to have come before that. The times of successive calls, of this and of
  // AnsweredFromCache, do not go back, unless the clock was set back: the time
  // until then counts as awake.
  void DisksUsed(absl::Time quiet_until, absl::Time at);

  // The cache answered, at `at`, a request that would have needed the disks.
  void AnsweredFromCache(absl::Time at);

  // Each history until `now`, a sleep that lasts included.
  Rows Report(absl::Time now) const;

 private:
  class History {
   public:
    explicit History(absl::Time start) : last_use_(start) {}
    // A use at `at`.
    void Use(absl::Time at);
    // In use, or taken to be, until `at`.
    void AwakeUntil(absl::Time at) { last_use_ = at; }
    absl::Time last_use() const { return last_use_; }
    // What the disks of kSpindownTimes[`which`] did until `now`.
    Disks Until(size_t which, absl::Time now) const;

   private:
    absl::Time last_use_;
    std::array<Disks, kSpindownTimes.size()> disks_ = {};
  };

  History without_dcfs_;
  History with_dcfs_;
  std::array<int64_t, kSpindownTimes.size()> left_out_ = {};
};

}  // namespace dcfs

#endif  // DCFS_SPINUP_ESTIMATE_H_
