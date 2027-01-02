// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: UNLINK and RMDIR (dcfs/dir_cache_fs_names.cc:RemoveChild, as
// it is, with what it calls there and RecordPhase3Attrs), for crux-llvm, over
// the stubs of the database, the backing filesystem and the reply
// (removal_stubs.cc).

// Proved, from any state that has the cache's invariant (cache_invariant.h) and
// whatever fails: the request leaves the invariant, and has it at each commit
// and when the syscall is made, also in what a power cut leaves of the database
// then, so that it holds after any number of such requests; the caller is
// told of a removal exactly if there was one, and else the errno of the one
// step that ended the request: ENOENT for a name that is not there, EBUSY for a
// boundary stub and ESTALE for a directory or a stub with no row, else what the
// step failed with, whatever fails after it; the syscall is made as the caller
// (its uid), with CAP_DAC_OVERRIDE exactly if dcfs does not know its groups, by
// which the kernel has judged it, and the filesystem does not judge it itself;
// the kernel's attributes of both objects, and of no other, are
// dropped after any change and before the reply; the row of an open file stays;
// a removed object that the kernel holds is kept for it; nothing looks for the
// request's interrupt. Where nothing fails and no other change overlaps, all
// that is known is recorded: the absent name, both objects' attributes, and
// that the row of an object that is gone goes.
//
// With NFS, SOURCE is on a server that forgets a file with its last name and
// that may do what it is told and have its answer lost
// (Context::hidden_files). Then all this holds too, of the links and the names
// that programs may know of, and:
// - A file that a program may have by the name, or that has no other, is
//   hidden first: an unlinkat takes the name only if that was refused, or if
//   its row or the parent's could not be read. (A program may have a closed
//   file so too, mapped.)
// - A hidden name stays while the file is open or is kept for the kernel, and
//   goes with the file's row otherwise.
// - An answer that says that nothing was removed is of a name that is as it
//   was; if it is not, or that is not known, the answer is EINTR.
// - The names that wait in the parent are tried before phase 1.
// - No modification time from before the removal is kept after it.
// - If the client may have made a name of its own, both objects are suspect,
//   the directory is listed again, and neither is recorded as known.
// - A directory that the server says is not empty is emptied of hidden names,
//   and if that is done its removal is asked for again, of which all this
//   holds as if it were the first.
// - The note of a removed directory goes, and what was suspected of it.

// Assumed, as the contract of a lookup: that it leaves the invariant too, also
// where it makes the child's row. On NFS the clause links-old too, that a row
// that is marked current counts the links that programs know of: a removal
// leaves it, but no other request is shown to yet, nor a start (F3214).

// Not covered: on NFS, names that an earlier run left (HiddenFiles::IsPrior,
// Before::cache_missed_removals), two hidden names of the child, more than one
// that waits, that the listing is not read again if that could not be recorded
// (MarkDirComplete), the parent's attributes that may go stale unseen, that
// a name of the program's own may look like a hidden one (GiveWay), and what
// the change of a hidden name does (ChangeHiddenName, EmptyOfHiddenNames), of
// which the stubs say that it leaves the parent's attributes unknown; a parent
// that is a stub, other ids than these two, deletes
// refused earlier (RetryRefusedDeletes); a child whose row the resolve gave
// back from its removed record, which NoteRemoved settles (harness_settle.cc).
#include <cstdint>
#include <optional>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/removal_ghost.h"

#ifdef NFS
#include <cerrno>
#include <utility>

#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/nfs_removal_ghost.h"
#endif

namespace dcfs {
namespace {

template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

#ifdef NFS
constexpr bool kIsNfs = true;
#else
constexpr bool kIsNfs = false;
#endif

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    // Dropped before what follows is recorded, the kernel could be given the
    // old attributes again; after a failure nothing is.
    Check(g_removal.backing.asked && g_removal.transactions == 0, "drop-early");
    bool is_early = g_removal.in_flight && g_removal.backing.removed;
    // On NFS they are dropped also when a name of the client's is suspected,
    // which does not stand for the drop that is due later.
    Check(kIsNfs || !is_early, "drop-early");
    if (is_early) return absl::OkStatus();
    Check(!g_removal.replied, "drop-after-the-reply");
    InodeId id = static_cast<InodeId>(ino);
    Check(id == g_removal.parent || id == g_removal.child, "drop-of-another");
    if (id == g_removal.parent) g_removal.dropped_parent = true;
    if (id == g_removal.child) g_removal.dropped_child = true;
    if (Either("drop")) return AnyErrno();
    return absl::OkStatus();
  }
};

#ifdef RMDIR
constexpr bool kIsDir = true;
#else
constexpr bool kIsDir = false;
#endif

// After a removal in which nothing failed and that no other change overlapped,
// the cache says all that it may: the next lookup asks no disk.
void CheckAllIsRecorded() {
  const Database &db = g_removal.db;
  Check(db.name == LookupResult::Kind::kNegative, "absence-not-recorded");
#ifdef NFS
  // A hidden name that went after it changed the parent again.
  bool is_later = g_nfs.changed_later;
#else
  bool is_later = false;
#endif
  Check(is_later || g_removal.parent_suspect ||
            (db.parent.known && db.parent.fresh),
        "parent-not-recorded");
  bool gone = g_removal.is_dir || g_removal.backing.links == 0;
  if (gone && !g_removal.open && !g_removal.child_suspect) {
    Check(!db.child_row, "row-left");
  }
  if (!gone && !g_removal.open && !g_removal.written &&
      !g_removal.unseen_besides && !g_removal.child_suspect) {
    Check(db.child.known && db.child.fresh, "child-not-recorded");
  }
}

// What the caller is told.
void CheckAnswer(const absl::Status &answer) {
  Check(g_removal.replied || !answer.ok(), "no-reply");
  int told = g_removal.replied ? g_removal.errnum : StatusToErrno(answer);
  Check((told == 0) == g_removal.backing.removed, "answer");
  Check(told == g_removal.error, "another-errno");
}

// A database with the invariant, whichever it is.
Database AnyDatabase() {
  Database db;
  if (Either("name-found")) {
    db.name = LookupResult::Kind::kFound;
  } else if (Either("name-absent")) {
    db.name = LookupResult::Kind::kNegative;
  }
  db.parent_row = Either("parent-row");
  db.child_row = Either("child-row");
  db.parent.known = Either("parent-known");
  db.child.known = Either("child-known");
  db.child_links = Any32("cached-links");
  db.parent_dirty = Either("parent-dirty");
  db.child_dirty = Either("child-dirty");
  db.child_store_row = !db.child_dirty && Either("child-store-row");
  // (A directory's open is not kept, and it is stored to by requests alone.)
  db.child_held = !kIsDir && Either("child-held");
  db.child_held_written = Either("child-held-written");
  return db;
}

#ifdef NFS
// SOURCE's hidden files, whose own state is the stubs'.
void PutHiddenFiles(Context &ctx) {
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  ctx.hidden_files.emplace(*Cleared(notes.value), "",
                           std::move(*Cleared(silly_renames.value)));
  g_nfs.waits = Either("a-name-waits");
  g_nfs.opened_by_name = !kIsDir && Either("opened-by-the-name");
  g_nfs.hidden = !kIsDir && Either("hidden-before");
  g_nfs.links_before = g_removal.backing.links;
  g_nfs.parent_time_kept = g_nfs.child_time_kept = true;
}

void CheckHiddenFiles(const HiddenFiles &hidden_files) {
  Check(!hidden_files.Changing(), "change-not-ended");
  if (g_removal.backing.asked) {
    Check(!g_nfs.waits || g_nfs.waiting_tried, "still-waits");
  }
  Check(g_nfs.client_asked || !g_removal.backing.asked, "client-not-asked");
  Check(!g_nfs.emptied || g_removal.backing.asked, "not-asked-again");
  bool is_not_empty = g_removal.error == ENOTEMPTY || g_removal.error == EEXIST;
  if (kIsDir && g_removal.backing.asked && is_not_empty) {
    Check(g_nfs.emptying_tried || g_removal.row_unread, "not-emptied");
  }
  if (g_nfs.client_made) {
    Check(g_nfs.suspect && g_nfs.listed_again && g_nfs.reading_dropped,
          "clients-name-not-looked-for");
    Check(g_removal.dropped_parent && g_removal.dropped_child, "not-dropped");
  }
  if (!g_removal.backing.removed) return;
  Check(!g_nfs.parent_time_kept && !g_nfs.child_time_kept, "old-time-kept");
  if (kIsDir) {
    Check(g_nfs.suspicion_ended || g_removal.row_unread, "still-suspect");
    Check(g_nfs.fills_refused || g_removal.row_unread, "old-links-filled");
    Check(g_nfs.note_forgotten || g_nfs.note_unread || g_removal.row_unread,
          "note-left");
    return;
  }
  bool is_needed = g_nfs.opened_by_name || g_nfs.links_before == 1;
  Check(!is_needed || g_nfs.hidden_now || g_nfs.hiding_refused ||
            g_removal.row_unread,
        "file-lost");
  if (!g_removal.db.child_row && !g_removal.kept && !g_removal.forgotten) {
    Check(!g_nfs.hidden, "hidden-for-ever");
  }
  if (g_nfs.hidden_now && !g_removal.db.child_row && g_removal.counted &&
      !g_removal.hold_refused) {
    Check(g_removal.kept, "not-kept-for-the-kernel");
  }
}
#endif

// Red in the runs that show that there is such an answer.
void CheckVacuity([[maybe_unused]] bool success,
                  [[maybe_unused]] const absl::Status &answer) {
#ifdef VACUITY_ACCEPT
  // (The row of an open file stays.)
  if (success && !g_removal.forgotten &&
      g_removal.db.child_row == g_removal.open) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && g_removal.backing.asked) Check(false, "vacuity-refuse");
#endif
#ifdef A_FAILED_COMMIT_IS_KEPT
  Check(!g_removal.disk_has_a_failed_one, "failed-commit-kept");
#endif
}

// Any state that a request before this one may leave, and what this one meets.
void AnyStart() {
  g_removal.parent = kRemovedParent;
  g_removal.child = kRemovedChild;
  g_removal.is_dir = kIsDir;
  g_removal.on_nfs = kIsNfs;
  g_removal.caller = Any32("uid");
  g_removal.groups_unknown = Either("groups-unknown");
  g_removal.server_judges = Either("server-judges");
  g_removal.owns_parent = Either("owns-parent");
  g_removal.owns_child = Either("owns-child");
  g_removal.backing.name = Either("name");
  g_removal.backing.links = Any32("links");
  Assume(g_removal.backing.links > 0);
  g_removal.unlink = {
      .not_opened = Either("directory-not-opened"),
      .fails = Either("unlink"),
      .changes_though_it_fails = Either("changed-though-an-error")};
  // (A directory's open is not kept.)
  g_removal.open = !kIsDir && Either("open-in-dcfs");
#ifdef IS_OPEN
  Assume(g_removal.open == IS_OPEN);
#endif
  g_removal.written = !kIsDir && Either("written");
  g_removal.unseen_besides = !kIsDir && Either("stored-to-unseen");
  g_removal.parent_suspect = kIsNfs && Either("parent-suspect");
  g_removal.child_suspect = kIsNfs && Either("child-suspect");
  g_removal.unrecorded =
      g_removal.open && !g_removal.written && Either("open-unrecorded");
  g_removal.parent_unsynced = Either("parent-unsynced");
  g_removal.child_unsynced = Either("child-unsynced");
  g_removal.child_store_unsynced = !kIsDir && Either("store-unsynced");
  g_removal.counted = Either("held-by-the-kernel");
  g_removal.renames_held = kIsNfs || Either("renames-held-files");
  g_removal.db = AnyDatabase();
  g_removal.on_disk = AnyDatabase();
  AssumeTheInvariant();
  // (One with no row before is none that this request deletes.)
  g_removal.forgotten = !g_removal.db.child_row;
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  AnyStart();
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Kernel kernel;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.kernel_cache = &kernel;
  ctx.value.filesystem.removal_renames_held_files = g_removal.renames_held;
  ctx.value.filesystem.checks_the_requester = g_removal.server_judges;
#ifdef NFS
  PutHiddenFiles(ctx.value);
#endif
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());
  Storage<FuseRequest> request;

  absl::Status answer =
      g_removal.is_dir
          ? fs.value.Rmdir(state, request.value, g_removal.parent, "a")
          : fs.value.Unlink(state, request.value, g_removal.parent, "a");

  Check(g_removal.transactions == 0, "transaction-left-open");
  Check(!g_removal.in_flight, "mutation-left-open");
  CheckTheDatabaseIsTrue();
  CheckAnswer(answer);
  bool success = g_removal.replied && g_removal.errnum == 0;
  if (g_removal.backing.changed) {
    Check(g_removal.dropped_parent && g_removal.dropped_child, "not-dropped");
  }
  if (g_removal.backing.removed && !g_removal.db.child_row &&
      g_removal.counted && !g_removal.renames_held && !g_removal.hold_refused) {
    Check(g_removal.kept, "not-kept-for-the-kernel");
  }
  Check(!g_removal.kept || !g_removal.db.child_row, "kept-with-a-row");
#ifdef NFS
  CheckHiddenFiles(*ctx.value.hidden_files);
#endif
  if (success && !g_removal.failed && g_removal.owns_parent &&
      g_removal.owns_child) {
    CheckAllIsRecorded();
  }
  CheckVacuity(success, answer);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
