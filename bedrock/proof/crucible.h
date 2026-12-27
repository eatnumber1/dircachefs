// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls crux-llvm gives a program of its own (assume, assert, symbolic
// values). Their symbols are C's, so each declaration names its symbol with
// `__asm__`, and the function has a name of ours; a text, which the tool reads
// as a C string, is a `const void *`.
#ifndef DCFS_BEDROCK_PROOF_CRUCIBLE_H_
#define DCFS_BEDROCK_PROOF_CRUCIBLE_H_

#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"

namespace bedrock {

void CrucibleAssume(uint8_t condition, const void *absl_nonnull file,
                    int line) __asm__("crucible_assume");
void CrucibleAssert(uint8_t condition, const void *absl_nonnull what,
                    int line) __asm__("crucible_assert");
void CrucibleHavocMemory(void *absl_nonnull memory,
                         size_t length) __asm__("crucible_havoc_memory");
int8_t CrucibleInt8(const void *absl_nonnull name) __asm__("crucible_int8_t");
int64_t CrucibleInt64(const void *absl_nonnull name) __asm__(
    "crucible_int64_t");

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // DCFS_BEDROCK_PROOF_CRUCIBLE_H_
