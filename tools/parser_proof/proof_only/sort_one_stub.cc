// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// std::sort of the ids and of the handles that a stop goes through, for the
// proofs of a stop (harness_stop.cc, harness_written_stop.cc).

#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// std::sort of the ids and of the handles of the tables (SortedKeys), each of
// which has one at most. (libc++'s own makes pointers before the first element
// of so short a range, which it does not use and crux objects to.)
void SortIds(const int64_t *absl_nonnull first, const int64_t *absl_nonnull last, std::ptrdiff_t, bool) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyENS_6ranges"
    "4lessEPlLb1EEEvT1_S5_T0_NS_15iterator_traitsIS5_E15difference_typeEb");
void SortIds(const int64_t *absl_nonnull first,
             const int64_t *absl_nonnull last, std::ptrdiff_t, bool) {
  Check(last - first <= 1, "more-than-one-to-sort");
}
void SortHandles(const uint64_t *absl_nonnull first, const uint64_t *absl_nonnull last, std::ptrdiff_t, bool) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyENS_6ranges"
    "4lessEPmLb1EEEvT1_S5_T0_NS_15iterator_traitsIS5_E15difference_typeEb");
void SortHandles(const uint64_t *absl_nonnull first,
                 const uint64_t *absl_nonnull last, std::ptrdiff_t, bool) {
  Check(last - first <= 1, "more-than-one-to-sort");
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
