// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The last release of a file that was open when an earlier run ended, made by
// the start (dcfs/backing.cc:LateClose, as it is, with DecideReleaseRecord,
// WriteAttrs and MayStoreUnseen), for crux-llvm, over the stubs of the metadata
// cache and of the read by handle (start_stubs.cc).

// Proved, for whatever the last run left of the file, after a crash or a stop,
// on the same boot or another, and whatever fails:
// - at each commit, so in whatever a crash or a power cut leaves, nothing that
//   was owed is lost: an access time that a power cut may undo has a dirty row,
//   attributes that are not the backing filesystem's are not known without one,
//   and a held file's are unknown;
// - an error leaves the hold and the rows as they were, for the next start, and
//   comes only if a call of the database failed: a file, a row or a hold's copy
//   that cannot be read does not stop the start;
// - OK means that the hold has ended, and that the attributes, if known, are
//   what the backing filesystem has now, of a file with a link left, whose
//   times are times;

// - on NFS (ON_NFS), the attributes of a file that the server may still change
//   (HiddenFiles::IsSuspect) are not known;
// - no dirty row goes or changes its reason, and none is made where nothing
//   changed since the open, nor after a reboot, when nothing is read either;
// - a dirty row made here ends the clean shutdown in the same commit.

// Not covered: a file that is open again (its callers ask that first), which
// objects are held (the start's own proof), and a hold for writing with no
// mutation's row, which CloseWrittenHolds ends. That the copy says what it does
// is an assumption: if the file is as it was at the open, whatever a power cut
// may undo of it had its dirty row before. (The model's CloseClean,
// formal/dcfs_atime.tla.)

#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/start_ghost.h"
#include "tools/parser_proof/suspect_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

void AnyRow(StartRow &row) {
  row.known = Either("known");
  row.fresh = Either("fresh");
  row.rest_old = Either("rest-old");
  row.capability_old = Either("capability-old");
  row.dirty = Either("dirty");
  row.mutation = Either("mutation");
  row.store = Either("store");
  row.carried = Either("carried");
  row.held = Either("held");
  row.written = Either("written");
  row.copied = Either("copied");
}

void AnyObject(StartObject &object) {
  object.as_copied = Either("as-copied");
  object.read_since = Either("read-since");
  object.stored_since = Either("stored-since");
  object.links = Any32("links");
  object.times_are_times = Either("times");
  object.fill_allowed = Either("fill-allowed");
  // A power cut has undone what it could.
  Assume(!Rebooted() || (!object.read_since && !object.stored_since));
}

void CheckTheDirtyRow(const StartRow &before, const StartRow &row) {
  if (before.dirty) {
    Check(row.dirty && row.mutation == before.mutation &&
              row.store == before.store && row.carried == before.carried,
          "dirty-row-changed");
  } else if (row.dirty) {
    Check(!g_start.db.clean, "clean-with-a-new-row");
    Check(!Rebooted(), "marked-after-a-reboot");
  }
}

void CheckClosed(const StartDatabase &before, const StartRow &row,
                 const StartObject &object) {
  Check(!row.held, "hold-left");
  if (row.there && row.known) {
    Check(!g_suspect.is, "known-though-suspect");
    Check(row.fresh && object.links != 0 && object.times_are_times,
          "known-but-not-current");
  }
  // Where all could be read and is as it was, nothing is owed anew.
  bool unchanged = before.rows[0].copied && object.as_copied;
  if (unchanged && !g_start.failed && !Rebooted() &&
      !(row.dirty && row.mutation) && object.fill_allowed &&
      object.links != 0 && object.times_are_times && !g_suspect.is) {
    Check(row.known, "not-recorded");
    Check(row.dirty == before.rows[0].dirty, "marked-though-unchanged");
    Check(g_start.db.clean == before.clean, "clean-lost");
  }
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  bool rebooted = Either("rebooted");
  g_start.db.boot = rebooted ? LastSeen::kAnother : LastSeen::kThis;
  g_start.db.mount =
      !rebooted && Either("same-mount") ? LastSeen::kThis : LastSeen::kAnother;
  g_start.db.clean = Either("clean");
  StartRow &row = g_start.db.rows[0];
  StartObject &object = g_start.objects[0];
  AnyRow(row);
  AnyObject(object);
  AssumeNothingOwedIsLost();
  Assume(row.held);
  Assume(!row.written || (row.dirty && row.mutation));
  StartDatabase before = g_start.db;
  InodeId id = kStartIds[0];

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};

  g_suspect.id = id;
#ifdef ON_NFS
  g_suspect.is = Either("suspect");
  HiddenFilesOfNothing hidden_files;
  hidden_files.GiveTo(ctx.value);
#endif

  absl::Status answer = LateClose(ctx.value, state, id, rebooted);

  CheckNothingOwedIsLost();
  CheckTheDirtyRow(before.rows[0], row);
  if (answer.ok()) {
    CheckClosed(before, row, object);
  } else {
    Check(g_start.database_failed, "stopped-by-one-file");
    if (row.there) {
      Check(row.held && !row.known, "failed-but-hold-lost");
      Check(g_start.db.clean == before.clean, "failed-but-clean-changed");
    }
  }
#ifdef VACUITY_ACCEPT
  // Known again, and a dirty row made for it.
  if (answer.ok() && row.known && row.dirty && !before.rows[0].dirty) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && g_start.read[0]) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
