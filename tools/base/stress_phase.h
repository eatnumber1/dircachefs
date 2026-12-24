// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_BASE_STRESS_PHASE_H_
#define TOOLS_BASE_STRESS_PHASE_H_

#include <stddef.h>

#ifdef __cplusplus
#include "absl/base/nullability.h"

extern "C" {
int CompareStressFiles(const void *absl_nonnull left, size_t left_size,
                       const void *absl_nonnull right, size_t right_size);
}
#else
int CompareStressFiles(const void *left, size_t left_size, const void *right,
                       size_t right_size);
#endif

#endif  // TOOLS_BASE_STRESS_PHASE_H_
