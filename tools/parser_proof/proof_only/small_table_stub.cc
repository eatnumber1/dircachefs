// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The first insertion into a table of absl's that keeps its slots apart (the
// symbol below, in raw_hash_set.cc), as it is but for an assertion that crux
// cannot follow, that the address of the memory is a multiple of its alignment.
// The one entry of a small table has no hash. A second entry is refused.

#include <cstddef>
#include <cstdint>
#include <iterator>

#include "absl/base/nullability.h"
#include "absl/container/internal/raw_hash_set.h"
#include "absl/functional/function_ref.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
void *absl_nonnull
FirstInsertion(absl::container_internal::CommonFields &common, const absl::container_internal::PolicyFunctions &policy, absl::FunctionRef<size_t(size_t)>) __asm__(
    "_ZN4absl12lts_2026081718container_internal24PrepareInsertSmallNonSoo"
    "ERNS1_12CommonFieldsERKNS1_15PolicyFunctionsENS0_11FunctionRefIFmmEEE");
void *absl_nonnull FirstInsertion(
    absl::container_internal::CommonFields &common,
    const absl::container_internal::PolicyFunctions &policy,
    absl::FunctionRef<size_t(size_t)>) {
  if (common.capacity() == 1) {
    Check(common.empty(), "a-second-entry");
    common.increment_size();
    return common.slot_array(/*capacity=*/1);
  }
  common.set_capacity(1);
  absl::container_internal::RawHashSetLayout layout(
      /*capacity=*/1, policy.slot_size, policy.slot_align,
      /*has_infoz=*/false, /*blocked_element_count=*/0);
  auto *memory = static_cast<std::byte *>(::operator new(layout.alloc_size()));
  // NOLINTNEXTLINE(misc-include-cleaner): absl keeps the library to itself.
  using Control = absl::container_internal::ctrl_t;
  common.set_control(reinterpret_cast<Control *>(
      std::next(memory, static_cast<ptrdiff_t>(layout.control_offset()))));
  common.increment_size();
  return std::next(memory, static_cast<ptrdiff_t>(layout.slot_offset()));
}

// The seed of a hash table's order, which no result of a table depends on.
uint8_t TableSeed() __asm__(
    "_ZN4absl12lts_2026081718container_internal17NextHashTableSeedEv");
uint8_t TableSeed() { return 0; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
