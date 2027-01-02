// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a request that changes names (names_stubs.cc)
// keep for its harness: two names in one or two directories and the objects
// that they lead to, as the backing filesystem has them and as the cache's
// database says. A removal is of the first name, and of the object at
// kDestination.

// A place to write to is found by branches, as PlaceOf does, and not chosen as
// a value (`c ? a : b`, or a loop that keeps the last that fits): a write to a
// place that crux does not know makes it compare each later read with that
// place. With PlaceOf so, make_dir_on_nfs takes 0.6 GB and 34 s, before it took
// 19 GB and 279 s (2027-01-02).
#ifndef TOOLS_PARSER_PROOF_NAMES_GHOST_H_
#define TOOLS_PARSER_PROOF_NAMES_GHOST_H_

#include <linux/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// The objects, by their place in Names::objects, and their ids.
inline constexpr size_t kOldDirectory = 0;
inline constexpr size_t kNewDirectory = 1;
inline constexpr size_t kSource = 2;
inline constexpr size_t kDestination = 3;
inline constexpr size_t kObjects = 4;
inline constexpr size_t kNames = 2;
inline constexpr std::array<InodeId, kObjects> kIds = {3, 4, 7, 8};
// The object of a whiteout, or of a name that nobody has looked at.
inline constexpr InodeId kUnseen = 99;

// Of an open that fails, by which dcfs may find that objects are gone: which
// directories are. Any may be; none is; a parent is; or the one that is moved
// is, and no parent.
enum class DirectoriesThen : uint8_t {
  kAny = 0,
  kStay,
  kAParentIsGone,
  kOnlyTheMovedIsGone,
};

// An object: what the backing filesystem has, what dcfs has of it in memory,
// and whether the kernel's attributes of it were dropped.
struct Object {
  bool is_dir = false;
  bool is_symlink = false;
  uint64_t links = 1;
  bool changed = false;
  // Whether a power cut may undo a change that an earlier request made to it,
  // or a store of the kernel's own.
  bool change_unsynced = false;
  bool store_unsynced = false;
  // Whether this mutation alone changes it (Mutation::Owns); and whether the
  // mutation names it.
  bool owned = false;
  bool dirty = false;
  bool dropped = false;
  // Its row went because its handle reached nothing, or another object
  // (dcfs/backing.cc, ForgetStale), which says nothing of its links.
  bool forgotten = false;
  bool open = false;
  // Whether the kernel may store to it with no request (MayStoreUnseen).
  bool unseen = false;
  // On NFS: whether the client may have made a name of its own of it, or in it
  // (HiddenFiles::IsSuspect), which a read may then count. It is `unseen` then.
  bool suspect = false;
  // Whether it is suspect only since its next name may be one of those, while
  // what the database says of it was read before, and is true until then
  // (NoteNamedInLateDirectory). It is not `unseen` for that.
  bool known_though_late = false;
  // Whether what it may store is more than a time of access
  // (DirCacheFS::KernelMayWrite).
  bool written = false;
  bool counted = false;
  bool held = false;
  // Whether it is open for reading with no record of that, which the cache's
  // mark, durably gone, says of every file (dcfs/cache_mark.h).
  bool unrecorded = false;
  // Whether a delete of its row was refused, and is to be tried again
  // (PendingDeletes). Only a link's harness sets it.
  bool to_be_deleted = false;
  // Whether an open to hold it fails, and whether one did.
  bool hold_fails = false;
  bool hold_refused = false;
  DirectoriesThen directories_then = DirectoriesThen::kAny;
  bool kept = false;
  // Whether one of its times is no time. Whether phase 3 could not read it, or
  // read such a time; and the links that its row counted when the syscall was
  // made.
  bool no_times = false;
  // Whether phase 3's read of it fails.
  bool unreadable = false;
  bool unread = false;
  uint64_t counted_links = 0;

  bool operator==(const Object &) const = default;
};

// What the database says of an object, and of a name.
struct Row {
  bool present = true;
  bool known = false;
  // Whether read after the syscall.
  bool fresh = false;
  uint64_t links = 1;
  // Whether it holds no times, since no read gave any.
  bool without_times = false;
  // Whether this request inserted it.
  bool born = false;
  // Whether what it says was read while another change may have overlapped.
  bool overlapped = false;
  // Its hold's row (ObjectState).
  bool held = false;
  bool held_written = false;

  bool operator==(const Row &) const = default;
};
// The dirty row of an object, a mutation's or a store's, which outlives the
// object's own.
struct DirtyMark {
  bool dirty = false;
  bool store_row = false;

  bool operator==(const DirtyMark &) const = default;
};
struct Dentry {
  LookupResult::Kind kind = LookupResult::Kind::kUnknown;
  InodeId id = 0;

  bool operator==(const Dentry &) const = default;
};
struct NamesDatabase {
  std::array<Row, kObjects> rows;
  std::array<DirtyMark, kObjects> dirty_rows;
  std::array<Dentry, kNames> dentries;

  bool operator==(const NamesDatabase &) const = default;
};

// The reads of a new object, in the order in which they are made.
enum class Probe : uint8_t {
  kNone = 0,
  kGoneAgain,
  kOpen,
  kStatx,
  kHandle,
  kGeneration,
  kFindRow,
  kCachedTarget,
  kOpenByHandle,
  kReadTarget,
  kXattrs,
};

struct Names {
  std::array<Object, kObjects> objects;
  // What the old name and the new one hold: an id, or 0 for nothing.
  std::array<InodeId, kNames> holds = {};
  // The directory of each, a place in `objects`.
  std::array<size_t, kNames> directory = {kOldDirectory, kNewDirectory};
  uint32_t flags = 0;
  // Of a CREATE: whether the kernel saw the caller lack CAP_FSETID.
  bool kill_suidgid = false;
  bool renames_held = false;
  // Whether SOURCE is on NFS (nfs_names_ghost.h).
  bool on_nfs = false;
  // On NFS: the links of the object at kDestination once it has lost one,
  // chosen apart, as crux fails on the difference (an assertion in What4).
  uint64_t links_after = 0;
  // Whether the request is of the first name alone, a removal.
  bool one_name = false;
  // Whether a rename is of the object at kSource alone.
  bool one_object = false;
  // Whether it gives the object at kDestination the first name: a link, or the
  // making of the object.
  bool gives_a_name = false;
  // Whether a power cut may leave a commit that failed.
  bool keeps_failed_commits = true;
  // Whether what it would leave now is such a one's.
  bool disk_has_a_failed_one = false;
  bool makes_an_object = false;
  // Whether a CREATE makes it, which asks who its caller is once the syscall is
  // made, before the mutation ends: that decides what it opens.
  bool opens_what_it_makes = false;
  // Which read of the new object fails: runs apart, one for each.
  Probe failing_probe = Probe::kNone;
  // Whether dcfs knows, with no sync, that the new row is dirty
  // (DirtyState::durable).
  bool known_dirty = false;
  // The open that a CREATE makes: the kernel's handle, and whether the kernel
  // has a file of its own for its reads and writes.
  uint64_t handle = 0;
  bool passthrough = false;
  // Whether the new object has no name, a TMPFILE's; how many of dcfs's two
  // sets of it have it (holds_, tmpfiles_); and whether it was ever
  // held for writes.
  bool unnamed = false;
  uint32_t member_of = 0;
  bool ever_held = false;
  // Whether the request ends at a lookup: of a name that holds nothing or that
  // dcfs refuses, or of one that fails. In a run apart, for crux: the others
  // then have ids that it knows.
  bool ends_at_a_lookup = false;
  // Whether the syscall fails, if it is made, and whether it changed all
  // though it says so: runs apart too.
  bool fails = false;
  bool changes_though_it_fails = false;
  // If not 0, what the first one that fails says. Else that is any errno.
  int first_errno = 0;
  // Whether dcfs is shown a program that asks (CallerIsShownAProgram): the
  // kernel then asks again for a name that a failed syscall may have made.
  bool by_a_program = false;
  // Whether the owner of the object may be shown as another later, on an
  // idmapped SOURCE alone (OwnerMayShowOtherwise): the kernel is then to keep
  // no attributes of it.
  bool owner_may_change = false;
  // Whether another request recorded a new symlink with its target meanwhile.
  bool target_cached = false;
  // Whether one of the directories cannot be opened for it: a run apart too.
  // And whether that has come to pass.
  bool not_opened = false;
  bool open_refused = false;
  // Whether the row of the object that loses a name, or that of its directory,
  // could not be read before the change.
  bool row_unread = false;

  NamesDatabase db;
  // The database as a power cut may leave it: any state that it had since the
  // last commit that was durable, which one is chosen as it goes.
  NamesDatabase on_disk;
  // Whether the invariant is checked. The vacuity runs of a rename do without:
  // they only have to come to an answer.
  bool checks_the_invariant = true;
  // Whether a lookup after the syscall may record what it reads.
  bool lookups_record = true;
  int transactions = 0;
  bool ended = false;
  // Whether a statement or a transaction failed.
  bool failed = false;
  // Whether phase 1 made the names unknown, and until the mutation ends.
  bool begun = false;
  bool in_flight = false;
  // One of BeginGuardsOnly is too, which ends before that one.
  bool guards_only = false;
  // And the one of it that names the number of the directory that goes, on NFS.
  bool number_named = false;
  // Whether the syscall was made, and whether it said OK.
  bool asked = false;
  bool done = false;
  bool replied = false;
  int errnum = 0;
  // The errno of what ended the request before the syscall, or that this says;
  // and whether the name was found absent after it.
  int error = 0;
  bool found_absent = false;
  // Whether the caller could not be read (FuseRequest::Caller).
  bool no_caller = false;
  // Whether the reply is an entry, whether that was sent, and whether dcfs has
  // counted it as a lookup.
  bool entry_replied = false;
  bool entry_sent = false;
  bool lookup_counted = false;
  // The sets of dcfs that the object at kDestination was taken from before the
  // reply: DirCacheFS::tmpfiles_ (it has no name) and deletes_.
  std::array<const void *absl_nullable, 2> taken_from = {};
  // Who asks (its uid), and the mode and the device number that a new object is
  // asked for with.
  uint32_t caller = 0;
  uint32_t mode = 0;
  uint32_t device = 0;
  // Whether a TMPFILE that fails has begun to undo itself (EndWrites): what
  // fails from there on is the deletion of the row.
  bool undoing = false;

  bool operator==(const Names &) const = default;
};
extern Names g_names __asm__("proof_names_ghost");

// What a request would send its reply to: the stubs of the replies send none.
ReplySink &NoSink();

// The kernel's cache, whose attributes of an object a request drops.
class NamesKernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override;
};

// A size of what was read after the syscall, which a reply carries, and a
// nanosecond field that is no time.
inline constexpr int64_t kReadAfter = 1;
inline constexpr uint32_t kNoTime = 1'000'000'000;
// A statx of `id` now. The inode number says whose it is, and the device
// whether it was read after the syscall.
struct statx StatxOf(InodeId id);

// What a failure to open or to read `id` by its handle may do besides
// (dcfs/backing.cc:ForgetIfGone): its attributes become unknown, or its row
// goes, and so do those of directories that lead to it, which may be any that
// there is, alone too.
void MayForget(InodeId id, DirectoriesThen directories = DirectoriesThen::kAny);
// The syscall changes this object: what the cache says of it was made unknown,
// durably, before.
void Changes(size_t at);
// The nodeid of a directory that dcfs does not cross into, as another
// subvolume's (IsStub).
inline constexpr InodeId kBoundary = -1;
// NotFound, with no text.
absl::Status NoRow();
// Whether a statement or a transaction fails, and before each statement. One
// that fails does so alone, or ends the transaction that it is in.
bool Fails(const void *absl_nonnull name);
void CheckMayRun();
absl::Status FailedStatement();
// `failed`, which the caller is to be told of if it is before the change: it
// ends the request. And an errno of the syscall, which is told in any case.
absl::Status Told(absl::Status failed);
absl::Status RefusedSyscall();
// `failed`, which a TMPFILE's caller is to be told of, also after the file is
// made: nobody else sees it.
absl::Status ToldOfTheUnnamed(absl::Status failed);
// `mutation`, under which a request makes its syscall, names each of `ids`, and
// has not ended. (A stand-in that is compared with the kernel's has no
// request.)
void CheckIsUnder(const Mutation &mutation, std::initializer_list<InodeId> ids);
// Phase 2 of a request of `caller` that makes an object of the name `name`: it
// is there, or the errno says why not.
absl::Status MakeObject(const Mutation &mutation, const Credentials &caller,
                        std::string_view name);
// The reply of `entry`, which is sent once, and what it says is so.
absl::Status ReplyWithEntry(const EntryReply &entry);
// The number that the kernel has for the file of a passthrough open.
inline constexpr int32_t kBackingId = 5;
// What the dirty set is to say that a power cut may take of the new object: the
// object, until its directory is durable, or what is written to it too.
DirtyNeeds NeedsOfTheMade();
// What dcfs noted of it in memory (DirtyState::durable).
DirtyNeeds NotedNeeds();
// `fd` is of `id`, which dcfs has open.
void CheckIsOpen(InodeId id, const FileDescriptor &fd);

// The database after a commit: a power cut may leave that, and must leave no
// older one if it was durable.
void Committed(bool durable);
// ... that dcfs is told has failed, and goes on from `before`: a power cut may
// leave it all the same. (Assumed: a later commit that is told as durable is
// on the disk. On Linux a failed sync can lose what a later one then says is
// there; it is on dcfs to stop at the first, and on its VFS to let no later
// sync succeed.)
void FailedCommit(const NamesDatabase &before);

// An object and a name as the cache's invariant sees them, by `db`.
ObjectState ObjectIn(size_t at, const NamesDatabase &db);
NameState NameIn(size_t name, const NamesDatabase &db);

// Each clause of the invariant, of the database and of what a power cut may
// leave of it.
void EachClauseOfTheNames(ClauseSink says);

// What a request before this one left of the objects and names that a harness
// has chosen, what it has not chosen of them, and all of `on_disk`: any that
// have the cache's invariant (cache_invariant.h).
void AnyRest();
// What this one leaves, and a stop or a power cut may find at any moment: the
// same, and that a row that goes, goes with its object.
void CheckTheNamesAreTrue();

// The place of `id` in `objects`; kObjects if it is none of them. crux leaves
// out the branches that the id cannot take, and so knows the place if one is
// left. The call, which assumes nothing, is there for the compiler: without it,
// it makes the branches a choice of values.
inline size_t PlaceOf(InodeId id) {
  for (size_t at = 0; at < kObjects; ++at) {
    if (kIds[at] != id) continue;
    [[clang::nomerge]] Assume(true);
    return at;
  }
  return kObjects;
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NAMES_GHOST_H_
