// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a removal (removal_stubs.cc) keep for its
// harness: what the backing filesystem has, what the cache's database says of
// it, and how far the request is.
#ifndef TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_
#define TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"

namespace dcfs {

// The name and the two objects, as the backing filesystem has them.
struct Backing {
  bool name = false;
  uint64_t links = 0;
  // Whether the removal's syscall was made, and whether it said that it
  // removed the name. It may have changed something though it said an error.
  bool asked = false;
  bool removed = false;
  bool changed = false;
};

// The same, as the database says.
struct CachedAttrs {
  bool known = false;
  // Whether read after the syscall.
  bool fresh = false;
};
struct Database {
  LookupResult::Kind name = LookupResult::Kind::kUnknown;
  CachedAttrs parent;
  CachedAttrs child;
  bool parent_row = true;
  bool child_row = true;
  uint64_t child_links = 0;
  // Their dirty rows, a mutation's, and the hold of the child.
  bool parent_dirty = false;
  bool child_dirty = false;
  // A dirty row of the child's that is of a store unseen.
  bool child_store_row = false;
  bool child_held = false;
  bool child_held_written = false;
};

// The two objects' ids.
inline constexpr InodeId kRemovedParent = 3;
inline constexpr InodeId kRemovedChild = 7;

// What the removal's syscall does, chosen before it is made: that its directory
// cannot be opened for it, or that it fails, and then whether it changed all
// though it says so.
struct UnlinkChoice {
  bool not_opened = false;
  bool fails = false;
  bool changes_though_it_fails = false;
};

struct RemovalGhost {
  InodeId parent = 0;
  InodeId child = 0;
  bool is_dir = false;
  bool on_nfs = false;
  // The uid of the one who asks.
  uint32_t caller = 0;
  // Whether dcfs does not know its groups, and whether the filesystem judges it
  // by itself.
  bool groups_unknown = false;
  bool server_judges = false;
  Backing backing;
  UnlinkChoice unlink;
  Database db;
  // The database as a power cut may leave it: any state that it had since the
  // last commit that was durable, which one is chosen as it goes.
  Database on_disk;
  // Whether that is what a commit left that dcfs was told had failed.
  bool disk_has_a_failed_one = false;
  int transactions = 0;
  // Whether a statement's failure has ended the whole transaction.
  bool ended = false;
  // Whether any call but the reply and the drops failed, or answered less than
  // it could.
  bool failed = false;
  // Whether the lookup found the child.
  bool looked_up = false;
  // As `failed`, before the syscall that removes; and whether a row was not
  // read before it, or is not there.
  bool failed_before = false;
  bool row_unread = false;
  // The errno of what ended the request before it changed anything, or that the
  // syscall gave; 0 where nothing did.
  int error = 0;
  // Whether the child's row went because its handle was found to reach nothing,
  // or another object (dcfs/backing.cc, ForgetStale), which says nothing of the
  // links.
  bool forgotten = false;
  // The mutation: whether it began, is in flight, and whether no other
  // overlapped it, by object.
  bool begun = false;
  bool in_flight = false;
  // One of BeginGuardsOnly is in flight too, which ends before that one.
  bool guards_only = false;
  // And the one of it that names the number of the directory that goes, on NFS.
  bool number_named = false;
  bool owns_parent = false;
  bool owns_child = false;
  // The reply, and the drops of the kernel's attributes.
  bool replied = false;
  int errnum = 0;
  bool dropped_parent = false;
  bool dropped_child = false;
  // What dcfs keeps of the child in memory: open, its nodeid held by the
  // kernel, a descriptor taken before the syscall (or refused), and the record
  // that serves a removed object to the kernel.
  bool open = false;
  // A written file (WrittenFiles), and one that the kernel may store to unseen
  // for another reason than that, or than an open.
  bool written = false;
  bool unseen_besides = false;
  // On NFS: whether the client may have made a name of its own of the child, or
  // in the parent (HiddenFiles::IsSuspect). What is read of either then may
  // count that name.
  bool parent_suspect = false;
  bool child_suspect = false;
  // Open for reading, with no record of that (ObjectState::unrecorded).
  bool unrecorded = false;
  // Whether a power cut may undo an earlier change of either, or a store.
  bool parent_unsynced = false;
  bool child_unsynced = false;
  bool child_store_unsynced = false;
  bool counted = false;
  bool renames_held = false;
  bool held = false;
  bool hold_refused = false;
  bool kept = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern RemovalGhost g_removal __asm__("proof_removal_ghost");

// The two objects and the name as the cache's invariant sees them, by `db`.
ObjectState ParentIn(const Database &db);
ObjectState ChildIn(const Database &db);
NameState NameIn(const Database &db);

// What a request before this one left: the cache's invariant
// (cache_invariant.h) and nothing more.
void AssumeTheInvariant();
// What this one leaves, and a stop or a power cut may find at any moment: the
// same, and a row that goes, goes with its object.
void CheckTheDatabaseIsTrue();

// For the stubs of what only a source on NFS needs (nfs_removal_stubs.cc).
//
// Whether this call fails, or answers less than it could.
bool Fails(const void *absl_nonnull name);
// `failed`, which the caller must be told of if it ends the request.
absl::Status Told(absl::Status failed);
// An error of phase 2, which the caller must be told of whatever fails after.
absl::Status FailedSyscall();
// NotFound, with no text.
absl::Status NoRow();
// What a failure to open or to read `id` by its handle may do besides: its row
// goes, and what the database knows by it.
void MayForget(InodeId id);
// After a commit: a power cut may leave the database as it is, and must leave
// no older one if that was `durable`.
void Committed(bool durable);
// After a commit that dcfs is told has failed, and goes on from `before`: a
// power cut may leave it all the same. (Assumed: a later commit that is told as
// durable is on the disk. On Linux a failed sync can lose what a later one then
// says is there; it is on dcfs to stop at the first, and on its VFS to let no
// later sync succeed.)
void FailedCommit(const Database &before);
// Before a call that takes the name out of `parent`, as `caller`.
void CheckMayRemove(const Mutation &mutation, uint32_t caller, InodeId parent);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_REMOVAL_GHOST_H_
