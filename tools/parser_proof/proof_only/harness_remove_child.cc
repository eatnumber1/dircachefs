// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: UNLINK and RMDIR (dcfs/dir_cache_fs.cc:RemoveChild, as it
// is, with what it calls there and RecordPhase3Attrs), for crux-llvm, over the
// stubs of the database, the backing filesystem and the reply
// (removal_stubs.cc).

// Proved, from any state that has the cache's invariant (cache_invariant.h) and
// whatever fails: the request leaves the invariant, and has it at each commit
// and when the syscall is made, also in what a power cut leaves of the database
// then, so that it holds after any number of such requests; the caller is
// told of a removal exactly if there was one, and else the errno of the one
// step that ended the request: ENOENT for a name that is not there, EBUSY for a
// boundary stub and ESTALE for a directory or a stub with no row, else what the
// step failed with, whatever fails after it; the syscall is made as the caller
// (its uid); the kernel's attributes of both objects, and of no other, are
// dropped after any change and before the reply; the row of an open file stays;
// a removed object that the kernel holds is kept for it; nothing looks for the
// request's interrupt. Where nothing fails and no other change overlaps, all
// that is known is recorded: the absent name, both objects' attributes, and
// that the row of an object that is gone goes.

// Assumed, as the contract of a lookup: that it leaves the invariant too, also
// where it makes the child's row.

// Not covered: a source on NFS, where the parent's attributes too may go
// stale unseen (Context::hidden_files) and the errors of dcfs/hidden_files.h
// are answered too; a parent that is a stub, other ids than these two, deletes
// refused earlier (RetryRefusedDeletes), and a commit that fails but is
// durable.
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
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "fusewire/kernel_cache.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/removal_ghost.h"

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

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    // Dropped before what follows is recorded, the kernel could be given the
    // old attributes again; after a failure nothing is.
    Check(g_removal.backing.asked && g_removal.transactions == 0, "drop-early");
    Check(!g_removal.in_flight || !g_removal.backing.removed, "drop-early");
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
  Check(db.parent.known && db.parent.fresh, "parent-not-recorded");
  bool gone = g_removal.is_dir || g_removal.backing.links == 0;
  if (gone && !g_removal.open) Check(!db.child_row, "row-left");
  if (!gone && !g_removal.open && !g_removal.written &&
      !g_removal.unseen_besides) {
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
  db.child_held = Either("child-held");
  db.child_held_written = Either("child-held-written");
  return db;
}

void Prove() {
  g_removal.parent = kRemovedParent;
  g_removal.child = kRemovedChild;
  g_removal.is_dir = kIsDir;
  g_removal.caller = Any32("uid");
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
  g_removal.written = !kIsDir && Either("written");
  g_removal.unseen_besides = !kIsDir && Either("stored-to-unseen");
  g_removal.unrecorded =
      g_removal.open && !g_removal.written && Either("open-unrecorded");
  g_removal.parent_unsynced = Either("parent-unsynced");
  g_removal.child_unsynced = Either("child-unsynced");
  g_removal.child_store_unsynced = !kIsDir && Either("store-unsynced");
  g_removal.counted = Either("held-by-the-kernel");
  g_removal.renames_held = Either("renames-held-files");
  g_removal.db = AnyDatabase();
  g_removal.on_disk = AnyDatabase();
  AssumeTheInvariant();
  // (One with no row before is none that this request deletes.)
  g_removal.forgotten = !g_removal.db.child_row;
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Kernel kernel;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.kernel_cache = &kernel;
  ctx.value.filesystem.removal_renames_held_files = g_removal.renames_held;
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());
  Storage<FuseRequest> request;

  absl::Status answer =
      g_removal.is_dir ? fs.value.Rmdir(request.value, g_removal.parent, "a")
                       : fs.value.Unlink(request.value, g_removal.parent, "a");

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
  if (success && !g_removal.failed && g_removal.owns_parent &&
      g_removal.owns_child) {
    CheckAllIsRecorded();
  }
#ifdef VACUITY_ACCEPT
  if (success && !g_removal.db.child_row && !g_removal.forgotten) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && g_removal.backing.asked) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
