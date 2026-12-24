// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_BASE_PROGRESS_H_
#define TOOLS_BASE_PROGRESS_H_

#include <stddef.h>

#ifdef __cplusplus
#include <ctime>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"

namespace dcfs {

// The line a guest script prints to mark a step of a boot: "PROGRESS <tag>
// <step> <seconds>.<nanoseconds>", the nanoseconds as nine digits, the
// format `date +%s.%N` printed.
std::string ProgressLine(std::string_view tag, std::string_view step,
                         const std::timespec &now);

}  // namespace dcfs

extern "C" {
// testutil progress <tag> <step>...: prints the ProgressLine of one step to
// stdout, stamped with the realtime clock, and flushes. testutil.c calls it
// once per step. Returns the exit status: 0, or 1 when stdout failed.
int TestutilProgress(const void *absl_nonnull tag, size_t tag_size,
                     const void *absl_nonnull step, size_t step_size);
}
#else
int TestutilProgress(const void *tag, size_t tag_size, const void *step,
                     size_t step_size);
#endif

#endif  // TOOLS_BASE_PROGRESS_H_
