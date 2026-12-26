// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The find of the written files' table (dcfs/written_files.h: entries_), whose
// hash crux cannot follow: it answers from the ghost (release_ghost.h). Apart
// from release_stubs.cc, because no file that has the table's header can define
// its symbol.
#include <cstdint>

#include "absl/base/nullability.h"
#include "tools/parser_proof/release_ghost.h"

namespace dcfs {
namespace {

// The inode's slot: its id, and an entry that nothing looks into.
struct {
  int64_t id = 0;
} g_slot;
constexpr signed char kFull = 1;

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.

// An iterator of absl's table as it lies in memory: the control byte, whose
// sign says full, and the slot.
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
Found FindWritten(const void *absl_nonnull, const int64_t &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs12WrittenFiles5EntryEEEJEE4findIlEENS8_8"
    "iteratorERKl");
Found FindWritten(const void *absl_nonnull, const int64_t &id) {
  if (id != g_release.id || !g_release.in_written_files) return {};
  g_slot.id = id;
  return {.control = &kFull, .slot = &g_slot};
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
