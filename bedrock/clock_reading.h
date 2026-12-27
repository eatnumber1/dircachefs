// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_CLOCK_READING_H_
#define BEDROCK_CLOCK_READING_H_

#include <type_traits>

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace bedrock {

// What a read of a clock gave: the time, or the errno of its failure. An
// absl::StatusOr<absl::Time> in the two registers a call returns, as every
// request reads the clock: the StatusOr, which goes through memory, cost an
// fsync 1.5 % more instructions.
class [[nodiscard]] ClockReading {
 public:
  // Implicit, as StatusOr's.
  explicit(false) ClockReading(absl::Time time) : time_(time) {}
  static ClockReading Failed(int error_number) {
    ClockReading reading = absl::InfinitePast();
    reading.error_number_ = error_number;
    return reading;
  }

  bool ok() const { return error_number_ == 0; }
  // The time of a reading that is ok().
  absl::Time operator*() const { return time_; }
  absl::Time TimeOrInfinitePast() const { return time_; }
  absl::StatusOr<absl::Time> ToStatusOr() const;

 private:
  absl::Time time_;  // InfinitePast of a failure
  int error_number_ = 0;
};
static_assert(sizeof(ClockReading) == 2 * sizeof(void *) &&
              std::is_trivially_copyable_v<ClockReading>);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_CLOCK_READING_H_
