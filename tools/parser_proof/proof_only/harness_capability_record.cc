// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether what was read of a file's capability may be recorded
// (dcfs/metadata_cache.cc: MayRecordCapability, MayBePunched), for crux-llvm.
//
// Proved, for any file and any one that is written, that was reinstated and
// that is open for writing, or where there is no such table:
// - of a file that no mapping may punch, present or absent may be recorded;
// - of one that a mapping may punch, a present one never, and an absent one
//   only by a mutation's phase 3 or while the file is open for writing.
//
// Not covered: that each record of one asks this; a table of several files.

#include <cstdint>
#include <memory>

#include "absl/container/flat_hash_set.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

void Prove() {
  InodeId id = static_cast<InodeId>(Any64("id"));
  int64_t written_id = static_cast<int64_t>(Any64("written"));
  int64_t reinstated_id = static_cast<int64_t>(Any64("reinstated"));
  int64_t open_id = static_cast<int64_t>(Any64("open-for-write"));
  Storage<WrittenFiles> written;
  std::construct_at(&written.value);
  ChangeClock answers;
  written.value.Add(AnswerMark(answers, written_id), written_id);
  Storage<RemovedIdentities> removed;
  std::construct_at(&removed.value);
  // A clock of its own: the proofs' table holds one entry.
  ChangeClock of_removed;
  removed.value.NoteReinstated(AnswerMark(of_removed, reinstated_id),
                               reinstated_id);
  Storage<absl::flat_hash_set<int64_t>> open;
  std::construct_at(&open.value);
  open.value.insert(open_id);

  // Of the Context what MayRecordCapability looks at.
  Storage<Context> storage;
  Context &ctx = *Cleared(storage.value);
  bool writes = Either("written-files");
  bool reinstates = Either("removed-objects");
  bool opens = Either("open-files");
  if (writes) ctx.written = &written.value;
  if (reinstates) ctx.removed = &removed.value;
  if (opens) ctx.open_for_write = &open.value;
  bool present = Either("present");
  bool phase_3 = Either("phase-3");

  bool may = MayRecordCapability(
      ctx, id, present,
      phase_3 ? CapabilityRecord::kPhase3 : CapabilityRecord::kFill);

  bool punched =
      (writes && written_id == id) || (reinstates && reinstated_id == id);
  bool open_for_write = opens && open_id == id;
  if (!punched) Check(may, "not-recorded-of-an-unmapped-file");
  if (punched && present) Check(!may, "a-present-one-recorded");
  if (punched && !present) {
    Check(may == (phase_3 || open_for_write), "an-absent-one");
  }
#ifdef VACUITY_ACCEPT
  Check(!(may && punched), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(may, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
