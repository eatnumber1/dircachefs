// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two steps by which a start on NFS learns what the server may still change
// (dcfs/metadata_cache.h), for harness_start_run.cc: their contracts, in the
// ghost of start_ghost.h. harness_late_rows.cc proves the first.
#include <cstddef>
#include <span>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/start_ghost.h"

namespace dcfs {
namespace {

bool FailsHere(const void *absl_nonnull what) {
  bool fails = Either(what);
  g_start.failed = g_start.failed || fails;
  g_start.database_failed = g_start.database_failed || fails;
  return fails;
}

}  // namespace

absl::Status NoteLateObjects(Context &, HiddenFiles &,
                             std::span<const InodeId> mutated) {
  // It tells a change that was under way by the attributes that are unknown,
  // which the recovery makes of every object with a mark.
  Check(!g_start.recovered, "noted-after-the-recovery");
  Check(!g_start.late_rows_found, "late-rows-found-before-the-note");
  for (InodeId id : mutated) g_start.noted_late.at(StartIndex(id)) = true;
  g_start.late_noted = true;
  return FailsHere("note-late") ? AnyDatabaseError() : absl::OkStatus();
}

absl::Status FindLateRows(Context &, HiddenFiles &) {
  // A late close may record what it reads, unless the row is known to be late.
  Check(!g_start.fill_begun, "late-rows-found-after-a-late-close");
  g_start.late_rows_found = true;
  return FailsHere("find-late") ? AnyDatabaseError() : absl::OkStatus();
}

}  // namespace dcfs
