// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::flat_hash_set<int64_t>'s find and insert: their hash, which crux cannot
// follow, is not run, and what the set holds is the ghost's (id_set_ghost.h).
// Apart from the other stubs: a file whose headers use such a set themselves
// cannot define these.
#include <cstdint>

#include "absl/base/nullability.h"
#include "tools/parser_proof/id_set_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// What an iterator points at: no caller reads the slot.
constexpr signed char kFull = 1;
int64_t g_slot __asm__("proof_id_set_slot") = 0;

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// An iterator of absl's table as it lies in memory: the control byte, whose
// sign says full, and the slot.
struct FoundId {
  const signed char *absl_nullable control;
  int64_t *absl_nullable slot;
};
struct InsertedId {
  FoundId at;
  bool is_new;
};
FoundId FindId(const void *absl_nonnull set, const int64_t &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashSetPolicyIlEEJEE4findIlEENS5_8iteratorERKl");
FoundId FindId(const void *absl_nonnull set, const int64_t &id) {
  if (!IsInSet(set, id)) return {};
  return {.control = &kFull, .slot = &g_slot};
}
// `emplace` holds a reference to the set, and nothing else.
InsertedId
InsertId(const void *absl_nonnull const *absl_nonnull emplace, const int64_t &id, const int64_t &value) __asm__(
    "_ZNK4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashSetPolicyIlEEJEE19EmplaceDecomposableclIlJRKlEEENSt3__14pairINS5_"
    "8iteratorEbEERKT_DpOT0_");
InsertedId InsertId(const void *absl_nonnull const *absl_nonnull emplace,
                    const int64_t &id, const int64_t &value) {
  Check(id == value, "insert-another");
  bool is_new = !IsInSet(*emplace, id);
  AddToSet(*emplace, id);
  return {.at = {.control = &kFull, .slot = &g_slot}, .is_new = is_new};
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
