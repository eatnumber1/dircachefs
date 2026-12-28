// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dirty_ages.h"

#include <cstdint>
#include <optional>

#include "absl/time/time.h"

namespace dcfs {
namespace {

// chosen: a row waits at most this part of the wait longer, for eleven pairs of
// evenly spaced times and 17 of any.
constexpr int kPairsPerWait = 8;

}  // namespace

void DirtyAges::Note(absl::Time now, uint64_t seq, absl::Duration wait) {
  if (!pairs_.empty() && pairs_.back().at == now) {
    pairs_.back().seq = seq;
    return;
  }
  // The clock was set back: what a pair of the future says is not known.
  while (!pairs_.empty() && pairs_.back().at > now) pairs_.pop_back();
  // Of the pairs old enough, the newest says all that the others do.
  while (pairs_.size() > 1 && now - pairs_[1].at >= wait) pairs_.pop_front();
  // The newest pair is always the last one told, so that a row's age counts
  // through a time with no other; it moves while it is close to the one
  // before it.
  if (pairs_.size() > 1 &&
      now - pairs_[pairs_.size() - 2].at < wait / kPairsPerWait) {
    pairs_.back() = {.at = now, .seq = seq};
    return;
  }
  pairs_.push_back({.at = now, .seq = seq});
}

uint64_t DirtyAges::OldEnough(absl::Time now, absl::Duration wait) const {
  uint64_t seq = 0;
  for (const Pair &pair : pairs_) {
    if (now - pair.at < wait) break;
    seq = pair.seq;
  }
  return seq;
}

std::optional<absl::Time> DirtyAges::FirstSeen(uint64_t seq) const {
  for (const Pair &pair : pairs_) {
    if (pair.seq >= seq) return pair.at;
  }
  return std::nullopt;
}

}  // namespace dcfs
