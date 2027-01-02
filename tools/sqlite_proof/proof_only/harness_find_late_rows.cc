// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Which rows of the cache a start on NFS takes for objects that a killed run
// was changing (FindLateRows, dcfs/metadata_cache.cc), over the real SQLite,
// while any one system call fails with EIO, or none: the one with the number
// and the handle that were noted, and no other, though it has the same number,
// or the note is of an object that has no row. An error is of a call that
// failed. The connection has read nothing since the last change, so that it
// reads the files.
#include <array>
#include <cstdint>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "dcfs/sql_statements.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// The object that a run was changing is inode 2's. A second row, before it and
// one after it, has its number too, of an object that had it at another time.
constexpr WorldRow kLateRow = kWorldRows[1];
// Chosen: the first inode that the setup has no row of.
constexpr InodeId kEarlier = 6;
// Chosen: the one after it.
constexpr InodeId kLater = 7;

// The other note is of an object that had the number of inode 4.
constexpr WorldRow kOfAnotherNote = kWorldRows.back();
// Chosen: a byte that is no row's handle.
constexpr uint8_t kNoRowsHandle = 9;

constinit HiddenFiles *absl_nullable g_hidden = nullptr;

}  // namespace

void EndOfSetup() {
  AssertMayWaitForDisk();
  Context &ctx = World();
  Check(
      ctx.db
          .ExecScript("INSERT INTO inodes (id, backing_ino, backing_gen,"
                      " handle_type, handle, fuse_gen, attrs_valid) VALUES"
                      " (6, 7, 1, 1, x'06', 1, 0), (7, 7, 90, 2, x'02', 1, 0);")
          .ok(),
      "setup: rows of the same number");
  absl::StatusOr<HiddenNameNotes> notes =
      HiddenNameNotes::Open(ctx.cache, [] { return HiddenNameKey{}; });
  Check(notes.ok(), "setup: notes");
  // Nothing asks it.
  auto *silly_renames = new Storage<SillyRenames>;
  g_hidden = new HiddenFiles(*notes, kLastStart.boot.value_or(""),
                             std::move(*Cleared(silly_renames->value)));
  std::array late = {
      LateObject{.object = {.handle_type = 1, .bytes = {kLateRow.handle}},
                 .ino = kLateRow.backing_ino,
                 .changed = true},
      LateObject{.object = {.handle_type = 1, .bytes = {kNoRowsHandle}},
                 .ino = kOfAnotherNote.backing_ino,
                 .changed = true}};
  Check(g_hidden->AddLate(ctx.db, late).ok(), "setup: late objects");
  Check(BehindWorld().db.Prepared(kSqlFindMatchingInodes).ok(),
        "setup: a search");
  // Room for a mark of a row for each note: crux cannot follow the allocation
  // of a table.
  BehindWorld().answers.inflight.reserve(late.size());
  BehindWorld().answers.touched.reserve(late.size());
}

namespace {

// Not covered: what harness_get_row.cc does not; more than one such object.
void Prove() {
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  absl::Status found = FindLateRows(BehindWorld(), *g_hidden);
  g_os.armed = false;
  for (InodeId other : {kRootInode, kEarlier, kLater, kOfAnotherNote.id}) {
    Check(!g_hidden->IsLate(other), "another-row");
  }
  if (!found.ok()) {
    Check(g_os.failed && !absl::IsNotFound(found), "an-error-with-no-failure");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(g_hidden->IsLate(kLateRow.id), "the-row");
  Check(g_hidden->MayGetLateName(kLateRow.id), "of-the-change");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
