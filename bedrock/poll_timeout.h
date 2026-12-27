// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_POLL_TIMEOUT_H_
#define BEDROCK_POLL_TIMEOUT_H_

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace bedrock::syscalls {

// `timeout` as poll(2) takes it: milliseconds in an int, -1 to wait for ever
// (absl::InfiniteDuration()). An error for a negative one, and for a finite
// one that an int does not hold.
absl::StatusOr<int> PollMilliseconds(absl::Duration timeout);

}  // namespace bedrock::syscalls

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
namespace syscalls {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock::syscalls;
}  // namespace syscalls
}  // namespace dcfs

#endif  // BEDROCK_POLL_TIMEOUT_H_
