// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Apart from syscalls.cc because a RET_CHECK puts its line number into the
// binary: there, each line added above it changed //tools:stage, and with it
// the cache key of every remote test (tools/README.md, "stage").
#include "bedrock/poll_timeout.h"

#include <climits>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/ret_check.h"

namespace bedrock::syscalls {

absl::StatusOr<int> PollMilliseconds(absl::Duration timeout) {
  if (timeout == absl::InfiniteDuration()) return -1;
  RET_CHECK_GE(timeout, absl::ZeroDuration());
  RET_CHECK_LE(timeout, absl::Milliseconds(INT_MAX));
  return static_cast<int>(absl::ToInt64Milliseconds(timeout));
}

}  // namespace bedrock::syscalls
