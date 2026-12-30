// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What late_rows_stubs.cc keeps for harness_late_rows.cc: the rows of two
// objects, and what was noted of them.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_LATE_ROWS_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_LATE_ROWS_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

inline constexpr size_t kLateRows = 2;
// Their nodeids. Chosen: any that differ.
inline constexpr std::array<InodeId, kLateRows> kLateIds = {3, 7};

// How the cache answers for the row, and whether its attributes are current.
enum class RowIs : uint8_t { kThere, kNone, kNotRead };
struct LateRow {
  RowIs is = RowIs::kThere;
  bool known = false;
  bool asked = false;
};

struct LateRowsGhost {
  std::array<LateRow, kLateRows> rows;
  // The notes: whether they refuse one, how many calls there were since, and
  // which of the two objects the last had, as one of the change or not.
  bool refuses = false;
  int notes = 0;
  std::array<bool, kLateRows> noted = {};
  std::array<bool, kLateRows> changed = {};
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern LateRowsGhost g_late_rows __asm__("proof_late_rows_ghost");

// The inode number of the first. Chosen: no nodeid of the proof.
inline constexpr uint64_t kFirstLateIno = 100;
inline uint64_t LateInoOf(size_t i) { return kFirstLateIno + i; }
inline FileHandle LateHandleOf(size_t i) {
  return {.handle_type = 1, .bytes = {static_cast<uint8_t>(1 + i)}};
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_LATE_ROWS_GHOST_H_
