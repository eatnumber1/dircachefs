// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows and the notes (dcfs/metadata_cache.h, dcfs/hidden_name_notes.h) for
// harness_late_rows.cc.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/late_rows_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

LateRowsGhost g_late_rows;

// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
Raw<AttrAndHandle> RowAndHandle(Context &, InodeId id) __asm__(
    "_ZN4dcfs16GetAttrAndHandleERNS_7ContextEl");
// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
Raw<AttrAndHandle> RowAndHandle(Context &, InodeId id) {
  Check(id == kLateIds[0] || id == kLateIds[1], "another-row");
  size_t i = id == kLateIds[0] ? 0 : 1;
  LateRow &row = g_late_rows.rows.at(i);
  row.asked = true;
  AttrAndHandle found;
  found.attr.valid = row.known;
  found.attr.backing_ino = LateInoOf(i);
  found.handle = LateHandleOf(i);
  uintptr_t status = Inlined(0);
  if (row.is == RowIs::kNone) {
    status = Inlined(static_cast<int>(absl::StatusCode::kNotFound));
  }
  if (row.is == RowIs::kNotRead) {
    status = Inlined(static_cast<int>(absl::StatusCode::kDataLoss));
  }
  return {status, std::move(found)};
}

// (The class is dcfs's own, which has it as a member.)
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
absl::Status HiddenNameNotes::NoteLate(std::span<const LateObject> objects,
                                       std::string_view) {
  ++g_late_rows.notes;
  for (const LateObject &object : objects) {
    size_t i = object.ino == LateInoOf(0) ? 0 : 1;
    Check(object.ino == LateInoOf(i), "another-number");
    Check(object.object == LateHandleOf(i), "another-handle");
    Check(!g_late_rows.noted.at(i), "noted-twice");
    g_late_rows.noted.at(i) = true;
    g_late_rows.changed.at(i) = object.changed;
  }
  if (g_late_rows.refuses) return ErrnoToStatus(EIO, "note");
  return absl::OkStatus();
}

}  // namespace dcfs
