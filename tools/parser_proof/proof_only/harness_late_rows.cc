// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start and a request note of the objects that the NFS server may still
// change for a killed run (dcfs/metadata_cache.cc: NoteLateObjects and
// NoteNamedInLateDirectory, with dcfs/hidden_files.cc, as they are), for
// crux-llvm, over stubs of the row's read and of the notes
// (late_rows_stubs.cc).

// Proved of NoteLateObjects, for two objects with a mark, whatever their rows:
// - an object whose attributes are unknown is noted as one of the change, with
//   its inode number and handle, in one note with the other, and is late;
// - one whose attributes are current is not: its change had ended; nor is one
//   that has no row any more;
// - if a row cannot be read, or the note is refused, it says so, and nothing is
//   taken for late.

// Proved of NoteNamedInLateDirectory:
// - an object that is found in a directory of the change is noted, not as one
//   of the change, and its nodeid is late from then on, also if it was before;
// - in any other directory, one that is late for having been found among them,
//   nothing is read or noted;
// - if its row cannot be read, or the note is refused, it says so, and the
//   nodeid is what it was.

// Not covered: more than two objects; the statements, and so FindLateRows.
#include <array>
#include <cstddef>
#include <utility>

#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/late_rows_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

RowIs AnyRowIs() {
  if (Either("there")) return RowIs::kThere;
  return Either("none") ? RowIs::kNone : RowIs::kNotRead;
}

void AnyRows() {
  for (LateRow &row : g_late_rows.rows) {
    row.is = AnyRowIs();
    row.known = Either("known");
  }
  g_late_rows.refuses = Either("refuses");
}

bool ProveNoteOfTheChange(Context &ctx, HiddenFiles &hidden_files) {
  AnyRows();
  absl::Status noted = NoteLateObjects(ctx, hidden_files, kLateIds);

  bool all_read = true;
  for (const LateRow &row : g_late_rows.rows) {
    all_read = all_read && row.is != RowIs::kNotRead;
  }
  Check(noted.ok() == (all_read && !g_late_rows.refuses), "answer");
  Check(g_late_rows.notes == (all_read ? 1 : 0), "count-of-notes");
  for (size_t i = 0; i < kLateRows; ++i) {
    const LateRow &row = g_late_rows.rows.at(i);
    bool changing = row.is == RowIs::kThere && !row.known;
    Check(g_late_rows.noted.at(i) == (all_read && changing), "noted");
    Check(g_late_rows.changed.at(i) == g_late_rows.noted.at(i),
          "not-of-the-change");
    Check(hidden_files.late().contains(LateHandleOf(i)) ==
              (noted.ok() && changing),
          "late");
  }
  return noted.ok();
}

// The first is the directory, and the second is found there.
bool ProveNoteOfTheFound(Context &ctx, HiddenFiles &hidden_files) {
  bool is_late = Either("directory-late");
  bool of_the_change = is_late && Either("of-the-change");
  if (is_late) {
    LateObject directory = {.object = LateHandleOf(0),
                            .ino = LateInoOf(0),
                            .changed = of_the_change};
    Check(hidden_files.AddLate(ctx.db, SpanOf(&directory, 1)).ok(), "set-up");
    hidden_files.NoteHandle(AnswerMark(ctx.answers, kLateIds[0]), kLateIds[0],
                            directory.object);
  }
  bool was_late = Either("late-before");
  if (was_late) {
    LateObject object = {.object = LateHandleOf(1), .ino = LateInoOf(1)};
    Check(hidden_files.AddLate(ctx.db, SpanOf(&object, 1)).ok(), "set-up");
    hidden_files.NoteHandle(AnswerMark(ctx.answers, kLateIds[1]), kLateIds[1],
                            object.object);
  }
  g_late_rows.notes = 0;
  g_late_rows.noted = {};
  AnyRows();

  absl::Status noted = NoteNamedInLateDirectory(ctx, kLateIds[0], kLateIds[1]);

  const LateRow &row = g_late_rows.rows[1];
  Check(!g_late_rows.rows[0].asked, "directory-read");
  Check(row.asked == of_the_change, "read-for-nothing");
  bool is_read = of_the_change && row.is == RowIs::kThere;
  Check(g_late_rows.notes == (is_read ? 1 : 0), "count-of-notes");
  Check(g_late_rows.noted[1] == is_read, "noted");
  Check(!g_late_rows.noted[0] && !g_late_rows.changed[1], "of-the-change");
  Check(noted.ok() == (!of_the_change || (is_read && !g_late_rows.refuses)),
        "answer");
  Check(hidden_files.IsLate(kLateIds[1]) ==
            (was_late || (of_the_change && noted.ok())),
        "late");
  Check(!hidden_files.MayGetLateName(kLateIds[1]), "of-the-change");
  return noted.ok();
}

void Prove() {
  XattrContext ctx;
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles &hidden_files = ctx.get().hidden_files.emplace(
      *Cleared(notes.value), "", std::move(*Cleared(silly_renames.value)));
  bool noted = OF_THE_CHANGE ? ProveNoteOfTheChange(ctx.get(), hidden_files)
                             : ProveNoteOfTheFound(ctx.get(), hidden_files);
#ifdef VACUITY_ACCEPT
  Check(!noted, "vacuity-accept");
#elif defined(VACUITY_REFUSE)
  Check(noted, "vacuity-refuse");
#else
  static_cast<void>(noted);
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
