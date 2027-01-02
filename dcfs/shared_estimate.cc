// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/shared_estimate.h"

#include <atomic>
#include <cstddef>
#include <optional>

#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "bedrock/sharded.h"
#include "dcfs/spinup_estimate.h"

namespace dcfs {

void SharedEstimate::Start(absl::Time now) {
  absl::MutexLock lock(mutex_);
  estimate_.emplace(now);
  runs_.store(true, std::memory_order_relaxed);
}

void SharedEstimate::Stop() {
  absl::MutexLock lock(mutex_);
  runs_.store(false, std::memory_order_relaxed);
  estimate_.reset();
}

void SharedEstimate::Looked(std::optional<absl::Time> used_since,
                            absl::Time now) {
  absl::MutexLock lock(mutex_);
  if (!estimate_.has_value()) return;
  SpinupEstimate &estimate = *estimate_;
  // (First down, then through the CPUs: see noted_.)
  bool noted = noted_.exchange(false, std::memory_order_relaxed);
  if (noted || LookIsToBeTold(now)) {
    Answers answers = Take(now);
    if (answers.spared.has_value()) Tell(*answers.spared, estimate);
  }
  if (used_since.has_value()) estimate.DisksUsed(*used_since, now);
}

absl::Time SharedEstimate::LastLook(size_t cpu) {
  auto &own = answers_.At(cpu);
  absl::MutexLock lock(own.mutex);
  return own.value.last_look;
}

void SharedEstimate::Answered(size_t cpu, bool from_cache,
                              std::optional<absl::Time> spared) {
  auto &own = answers_.At(cpu);
  absl::MutexLock lock(own.mutex);
  ++(from_cache ? own.value.from_cache : own.value.passed_on);
  if (!spared.has_value()) return;
  Widen(own.value.spared, {.first = *spared, .last = *spared});
  // (Under the mutex: see noted_. Only read by all but the first.)
  if (!noted_.load(std::memory_order_relaxed)) {
    noted_.store(true, std::memory_order_relaxed);
  }
}

SharedEstimate::Totals SharedEstimate::Report(absl::Time now) {
  absl::MutexLock lock(mutex_);
  // (noted_ stays as it is: at worst the next look finds nothing.)
  Answers answers = Take(told_look_);
  Totals totals = {.from_cache = answers.from_cache,
                   .passed_on = answers.passed_on,
                   .spinups = std::nullopt};
  if (!estimate_.has_value()) return totals;
  SpinupEstimate &estimate = *estimate_;
  if (answers.spared.has_value()) Tell(*answers.spared, estimate);
  totals.spinups = estimate.Report(now);
  return totals;
}

void SharedEstimate::Widen(std::optional<Span> &span, const Span &by) {
  if (!span.has_value()) {
    span = by;
    return;
  }
  // (Not by std::min, which would have crux copy a time onto itself.)
  if (by.first < span->first) span->first = by.first;
  if (by.last > span->last) span->last = by.last;
}

SharedEstimate::Answers SharedEstimate::Take(absl::Time last_look) {
  Answers all;
  told_look_ = last_look;
  for (size_t cpu = 0; cpu < bedrock::Sharded<Answers>::kShards; ++cpu) {
    auto &own = answers_.At(cpu);
    absl::MutexLock lock(own.mutex);
    all.from_cache += own.value.from_cache;
    all.passed_on += own.value.passed_on;
    own.value.last_look = last_look;
    if (!own.value.spared.has_value()) continue;
    Widen(all.spared, *own.value.spared);
    own.value.spared.reset();
  }
  return all;
}

bool SharedEstimate::LookIsToBeTold(absl::Time now) const {
  return now < told_look_ || now - told_look_ >= kToldWithin;
}

void SharedEstimate::Tell(const Span &spared, SpinupEstimate &estimate) {
  estimate.AnsweredFromCache(spared.first);
  if (spared.last != spared.first) estimate.AnsweredFromCache(spared.last);
}

}  // namespace dcfs
