// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sync_failures.h"

#include <optional>

#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"

namespace dcfs {

std::optional<SyncFailures::Line> SyncFailures::Failed(absl::Time now,
                                                       int err) {
  // Between two lines that say the same.
  constexpr absl::Duration kInterval = absl::Minutes(1);
  absl::MutexLock lock(mutex_);
  bool repeat = last_failed_ && err == last_errno_;
  last_failed_ = true;
  if (repeat && now >= last_line_ && now - last_line_ < kInterval) {
    return std::nullopt;
  }
  last_line_ = now;
  last_errno_ = err;
  return Line{.last_good = last_good_};
}

void SyncFailures::Succeeded(absl::Time now) {
  absl::MutexLock lock(mutex_);
  last_good_ = now;
  last_failed_ = false;
}

}  // namespace dcfs
