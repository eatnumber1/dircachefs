// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_METADATA_CACHE_H_
#define DCFS_METADATA_CACHE_H_

#include <sys/stat.h>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/rename_plan.h"
#include "dcfs/subvolume.h"

// The metadata cache: typed reads and writes over the SQLite schema in
// dcfs/schema.sql. This layer is pure SQLite -- it performs no syscalls and
// never touches ctx.mounts; talking to the backing filesystem is the job of
// the layer above it.
//
// These are free functions rather than methods because the cache has no
// state of its own: all state lives in ctx.db (and statements are cached by
// the Connection, keyed by SQL text).
//
// Every write function runs as exactly one ctx.db.Transaction(), so it is
// atomic on its own, and nests (as a savepoint) inside a caller's
// transaction when the caller needs several writes to commit together.
//
// Identity model (see also schema.sql):
//  - An InodeId is the FUSE nodeid, never reused.
//  - A row's backing identity is (backing_ino, backing_gen), on the one
//    filesystem the database serves; hard links to one backing file share
//    one row.
//  - Each dentry is present (-> an inode), absent, unknown, or refused
//    (the name exists but dcfs refuses to cache it: a btrfs subvolume below
//    --source, see docs/limitations.md; it must never be reported as
//    absent). A name with no row
//    is absent if its directory's listing is complete (children_complete)
//    and unknown otherwise. Only a full listing (PopulateDirectory) sets
//    children_complete; no single-name operation clears it: phase 1 of a
//    mutation marks just its own names unknown.
//  - "Invalidating" a row deletes it; every dentry pointing at it becomes
//    unknown (schema.sql's inodes_delete_unknowns trigger), never absent,
//    whatever deleted it.
//  - The number of cached dentries for an inode is not its link count (only
//    some of its links may be cached), so removing a dentry never deletes
//    the inode row by itself; see DeleteInode().
namespace dcfs {

using InodeId = int64_t;
inline constexpr InodeId kRootInode = 1;

// The Version a fill took (see Fills vs. concurrent mutations below).
struct CacheFill {
  uint64_t seq = 0;
};

// Boundary stubs (schema.sql's `subvolumes`): a refused dentry is served as
// a stub directory whose nodeid is a subvolume's, 2^63 plus its tree id
// (dcfs/subvolume.h), as the kernel sees it (an unsigned 64-bit fuse_ino_t),
// which is a negative InodeId. inodes.id (AUTOINCREMENT) is always positive,
// so the two never meet, and backing.cc refuses backing inode numbers in that
// range (from Phase 14 on, nodeids are backing inode numbers).
inline bool IsStub(InodeId id) { return id < 0; }
// Whether `id` is made of an inode number (kDerivedNodeidBase).
inline bool IsDerivedNodeid(InodeId id) {
  return std::cmp_greater_equal(id, kDerivedNodeidBase);
}
inline InodeId StubId(const SubvolumeIdentity &subvolume) {
  return static_cast<InodeId>(subvolume.nodeid);
}
// Whether stub `id` is a snapshot placeholder's (kPlaceholderNodeidBase up).
inline constexpr InodeId kFirstPlaceholderStub =
    static_cast<InodeId>(kPlaceholderNodeidBase);
inline bool IsPlaceholderStub(InodeId id) {
  return id >= kFirstPlaceholderStub && id < 0;
}
// Whether stub `id` is a subvolume's (2^63 + its tree id, below the
// placeholders): every negative id below kFirstPlaceholderStub.
inline bool IsSubvolumeStub(InodeId id) { return id < kFirstPlaceholderStub; }

// Returns the reported birth time, including the epoch, or nullopt when
// STATX_BTIME is clear, regardless of the field's value. A reported
// timestamp that is no time (tv_nsec of a second or more; FromTimespec
// refuses it) is no birth time either: nullopt, and never a saturated time
// (F800). The kernel copies the filesystem's field into statx unchecked
// (fs/stat.c:cp_statx): ext4 can decode such a one from a corrupt inode
// (fs/ext4/ext4.h:ext4_decode_extra_time, Linux v7.3-rc7); only FUSE clamps it
// (fs/fuse/dir.c:fuse_do_statx), which is read and changes nothing here.
// Pinned: Ext4OptionsFactsTest.ABirthTimeMayHaveASecondOfNanoseconds
std::optional<absl::Time> KnownBtime(const struct statx &stx);

// The access, modification and change times as a file system reported them,
// nanoseconds of a second or more included.
struct RawTimes {
  struct timespec atime;
  struct timespec mtime;
  struct timespec ctime;
};

// The attributes of a row other than its times and identity, with
// struct stat's member names. It has no timespecs: the times live in
// CachedAttr::times (or a ReplyAttr's raw_times), and only the reply
// boundary (StatOf) builds a struct stat.
struct StatFields {
  ino_t st_ino = 0;
  mode_t st_mode = 0;
  nlink_t st_nlink = 0;
  uid_t st_uid = 0;
  gid_t st_gid = 0;
  dev_t st_rdev = 0;
  off_t st_size = 0;
  blkcnt_t st_blocks = 0;
  blksize_t st_blksize = 0;
};

// The access, modification and change times of a statx or a row, each a
// time (FromTimespec's, so finite and its nanoseconds under a second).
struct StatxTimeSet {
  absl::Time atime;
  absl::Time mtime;
  absl::Time ctime;

  friend bool operator==(const StatxTimeSet &, const StatxTimeSet &) = default;
};

struct CachedAttr {
  // False when the row's attributes are not known to be current
  // (inodes.attrs_valid = 0); `st` and the times then hold the last cached
  // values, if any, and should not be served.
  bool valid = false;
  // st_ino is the backing inode number; every other field comes from the
  // row. A reply's st_dev is 0 (the FUSE layer does not report it).
  StatFields st;
  // struct stat has no birth time, so it is reported separately. nullopt when
  // the row's birth time is NULL (unknown, schema v7). The writers store
  // only a birth time the backing reported (STATX_BTIME set, the epoch
  // included; KnownBtime) and NULL for one it did not; the writers that
  // keep (kAttrAssignments) bind a reported value only over a known one.
  std::optional<absl::Time> btime;
  // The access, modification and change times: nullopt when the row holds
  // none (its time columns are NULL: never set, or inserted from a statx
  // whose times were not times, BindAttrs), and no reply may then carry
  // them. A stored pair that is no time never becomes one: DecodeAttr
  // refuses it, a corrupt row (design.md: EIO).
  std::optional<StatxTimeSet> times;
  uint32_t fuse_gen = 0;
  uint64_t backing_ino = 0;
  uint64_t backing_gen = 0;
};

// The attributes one reply carries: a row's, or a row's with a statx's
// (WithStatx). Nothing records a ReplyAttr; the cache's writers take a
// statx, and a CachedAttr is what they read back.
struct ReplyAttr {
  CachedAttr attr;
  // Set by WithStatx, for a statx whose times are not all times (a
  // nanosecond field of a second or more): atime, mtime and ctime as the
  // backing reported them, which the reply carries as reported (StatOf)
  // with no attribute timeout (DirCacheFS::ReplyTimeoutFor). `attr`'s
  // times then stay the row's, none if it holds none. Also set for a
  // placeholder whose parent's atime is such (DirCacheFS::PlaceholderAttr).
  std::optional<RawTimes> raw_times = std::nullopt;
};

// The birth time as the fields that carry only values spell it (the trace's
// key and the identity events' sec/nsec): 0,0 when `attr` has none
// (nullopt). Known-versus-unknown travels beside the values, in
// NameProbe::btime_known and IdentityCheck's row_btime_known.
struct timespec BtimeOrZero(std::optional<absl::Time> btime);
struct timespec BtimeOrZero(const CachedAttr &attr);

// Whether `stx`'s access, modification and change times are all times
// (FromTimespec reads them). The kernel copies a file system's field into
// statx unchecked, so one can hold a nanosecond field of a second or more.
bool StatxTimesAreTimes(const struct statx &stx);

// The three times of `stx` parsed once, or nullopt where any is no time.
std::optional<StatxTimeSet> StatxTimes(const struct statx &stx);

// `attr` with its attributes (st, btime and times) replaced by `stx`'s, as a
// row that held `attr` would read back (GetAttr) once `stx` is recorded
// (UpdateAttr): a birth time `stx` does not report keeps `attr`'s known one,
// and a directory or symlink keeps `attr`'s access time if that is later.
// `valid` is left alone. For a fill's caller to answer from what it read even
// when the cache did not record it. A statx time that is no time is kept apart
// in `raw_times`, as reported (the caller logs it: FormatRawTimes), and the
// result's times stay `attr`'s.
ReplyAttr WithStatx(CachedAttr attr, const struct statx &stx);

// `stx`'s access, modification and change times as the backing reported
// them, unchecked.
RawTimes RawTimesOf(const struct statx &stx);

// `times` as a log line's words ("atime S.N, mtime S.N, ctime S.N"), each N
// nine digits at least, so 1.000000005 is not 1.5.
std::string FormatRawTimes(const RawTimes &times);

// Whether `attr`'s attributes (st, btime and times) are what
// WithStatx(attr, stx) would make them: recording `stx` would change
// nothing. False for a statx whose times are not times: UpdateAttr leaves
// such a row unknown.
bool SameAttrs(const CachedAttr &attr, const struct statx &stx);

// The struct stat a reply carries for `attr`: the fields of `attr.st`, and
// the three timespecs built from `attr.times` with TimespecFromTime, so what
// the kernel sees is what the cache holds. INTERNAL for a row that holds no
// times (no reply carries a stand-in for them), INVALID_ARGUMENT for a time
// TimespecFromTime refuses, which no value that came from FromTimespec or
// the row can be.
absl::StatusOr<struct stat> StatOf(const CachedAttr &attr);
// As above, with `reply.raw_times`, when set, as the three timespecs.
absl::StatusOr<struct stat> StatOf(const ReplyAttr &reply);

struct LookupResult {
  enum class Kind {
    kFound,     // A positive dentry; `id` is its inode.
    kNegative,  // A cached negative dentry: the name is known to be absent.
    kRefused,   // The name exists but is a refused subvolume boundary: it
                // must never be reported absent. It is served as a stub
                // directory; `id` is the stub's (IsStub).
    kUnknown,   // Nothing is known about this name: an unknown row, or no
                // row while the listing is incomplete.
  };
  Kind kind = Kind::kUnknown;
  // The inode for kFound, the stub for kRefused (0 if no stub was
  // recorded: a listing that could not record its result); 0 otherwise.
  InodeId id = 0;
};

// A boundary stub's row (schema.sql's `subvolumes`): the refused dentry
// (parent, name) it stands for, and its attributes, as GetAttr reads an
// inode's: valid, st_ino the stub's nodeid, fuse_gen its generation,
// backing_ino the same nodeid (a stub has no backing inode of its own; its
// inode number is its nodeid).
struct SubvolumeRow {
  InodeId id = 0;
  InodeId parent = 0;
  std::string name;
  CachedAttr attr;
};

struct UpsertResult {
  InodeId id = 0;
  uint32_t fuse_gen = 0;
  // True iff this call inserted the row: under a new nodeid, or under the
  // nodeid of a removed record that holds the object (row F1632).
  bool created = false;
};

// --- Reads ----------------------------------------------------------------

// What is cached about (parent, name); see the identity model above. A
// name with no row reads kNegative in a complete listing, kUnknown
// otherwise.
absl::StatusOr<LookupResult> CachedLookup(Context &ctx, InodeId parent,
                                          std::string_view name);

// NotFound if there is no row for `id` (e.g. it was invalidated; the FUSE
// layer answers ESTALE). InvalidArgument for a row that holds a value out
// of its column's range, a corrupt or foreign one.
absl::StatusOr<CachedAttr> GetAttr(Context &ctx, InodeId id);

// The row of stub `id` (IsStub): the one inserted last, if another name
// holds it too. NotFound if it has none (its dentry is no longer refused, or
// never was).
absl::StatusOr<SubvolumeRow> GetSubvolume(Context &ctx, InodeId id);

// How many stub rows have been deleted since the cache was made (a trigger
// counts them), a point read.
absl::StatusOr<int64_t> GetSubvolumeRowsDropped(Context &ctx);

// NotFound if there is no row for `id`. No production caller reads the
// generation on its own today (GetAttr's CachedAttr::fuse_gen covers every
// current need); kept as the single-field counterpart to GetAttr, exercised
// by its own test (FuseGenerations).
absl::StatusOr<uint32_t> GetGeneration(Context &ctx, InodeId id);

// Callback for ListDir. `next_cursor` is the cursor to pass to ListDir to
// resume after this entry. Return true to continue, false to stop.
using ListDirCallback = absl::FunctionRef<absl::StatusOr<bool>(
    std::string_view name, InodeId child, int64_t next_cursor)>;

// As ListDirCallback, with `attr`: the child's row read in the same query as
// its dentry (GetAttr's result), or null when the row's attributes are not
// valid or the child is a stub (the caller then reads them its own way).
// Valid only during the call.
using ListDirAttrsCallback = absl::FunctionRef<absl::StatusOr<bool>(
    std::string_view name, InodeId child, int64_t next_cursor,
    const CachedAttr *absl_nullable attr)>;

// What a directory says of a name in it (getdents64).
struct ListedAs {
  uint64_t ino = 0;
  mode_t type = 0;  // S_IFMT's bits; 0 if it does not say
};

// What a listing gives of each name.
enum class ListingOf {
  kNames,    // what its directory says of it: a READDIR
  kObjects,  // the attributes of what it leads to, too: a READDIRPLUS
};

// As ListDirAttrsCallback, with `listed`: what the directory says of a listed
// name, whose object nobody has looked at (`child` is 0); null for any other.
using ListNamesCallback = absl::FunctionRef<absl::StatusOr<bool>(
    std::string_view name, InodeId child, int64_t next_cursor,
    const CachedAttr *absl_nullable attr,
    const ListedAs *absl_nullable listed)>;

// Calls `cb` for each present dentry of `dir` after `cursor` (0 starts
// from the beginning), and each refused one (with its stub as `child`), in
// a stable order: cursors are dentry rowids, and updating an existing
// dentry in place (LinkDentry onto an existing name) keeps its
// rowid. Absent and unknown entries are skipped: the caller must make sure
// the listing is complete first (IsDirComplete). `cb` may call other cache
// functions, including writes: no statement is held open across a
// callback.
absl::Status ListDir(Context &ctx, InodeId dir, int64_t cursor,
                     ListDirCallback cb);

// How many dentries ListDir reads per query. ListDir materializes each
// batch before running callbacks so that no cursor is open while a callback
// runs; this bounds the memory that costs.
inline constexpr int64_t kListDirBatch = 64;

// ListDir, handing each entry's valid attributes to the callback too: one
// join instead of a GetAttr per entry.
//
// `batch_rows` (at most kListDirBatch, the default) is how many rows each query
// reads: a caller that can use only a few (a reply that holds 25 entries)
// asks for about that many instead of paying for them all; more are read, a
// batch at a time, if the callback keeps going.
absl::Status ListDir(Context &ctx, InodeId dir, int64_t cursor,
                     ListDirAttrsCallback cb,
                     int64_t batch_rows = kListDirBatch);

// ListDir, and, for a listing of kNames, the listed names in their places.
absl::Status ListEntries(Context &ctx, InodeId dir, int64_t cursor,
                         ListingOf of, ListNamesCallback cb,
                         int64_t batch_rows = kListDirBatch);

// Whether `dir`'s listing is complete: every name without a row is absent
// (children_complete; a missing directories row counts as incomplete).
absl::StatusOr<bool> ChildrenComplete(Context &ctx, InodeId dir);

// What a listing of `dir` from `cursor` on must know before it reads the cache.
struct ListingState {
  bool complete = false;  // ChildrenComplete
  // The ListDir cursor of the first name after `cursor` that must be probed
  // before the listing gives it or one behind it, if any: an unknown one, but
  // for a listed one in a listing of kNames.
  std::optional<int64_t> first_unknown;
};
absl::StatusOr<ListingState> GetListingState(
    Context &ctx, InodeId dir, int64_t cursor,
    ListingOf of = ListingOf::kObjects);

// Whether every name of `dir` is known, so that a listing of kNames can be
// served from the cache: its listing is complete (ChildrenComplete), and no
// row is unknown that is not a listed one -- a listing must neither list nor
// silently omit a name that may be there or not.
absl::StatusOr<bool> IsDirComplete(Context &ctx, InodeId dir);

// NotFound if no target is cached for `id`.
absl::StatusOr<std::string> CachedReadlink(Context &ctx, InodeId id);

// Xattrs: each name is present (with a value), absent, or unknown. A name
// with an xattrs row has the row's state; a name without one is absent if
// the set is complete (xattrs_complete: the name set is known) and unknown
// otherwise. Only a full listing (ReplaceXattrs) makes the set complete,
// and only MarkXattrsUnknown/RecoverDirty make it incomplete; single-name
// writes (ForgetXattr/SetXattr/RemoveXattr) leave it alone.

// The names of all of `id`'s present xattrs, sorted; nullopt if the set is
// not complete or any name in it is unknown (a listing must not omit a
// name that may exist). NotFound if there is no row for `id`.
absl::StatusOr<std::optional<std::vector<std::string>>> ListXattrs(Context &ctx,
                                                                   InodeId id);

// The value of xattr `name` if present; NotFound if absent; nullopt if
// unknown (see above). Also NotFound if there is no row for `id`.
absl::StatusOr<std::optional<std::string>> GetXattr(Context &ctx, InodeId id,
                                                    std::string_view name);

// NotFound if there is no row for `id` or the row has no handle;
// InvalidArgument as GetAttr if its handle type is no such value.
absl::StatusOr<FileHandle> GetHandle(Context &ctx, InodeId id);

// What GetAttr and GetHandle return for `id`, from one read of its row: the
// same errors, the attributes' first (NotFound for no row, or a corrupt
// one), then NotFound for a row with no handle.
struct AttrAndHandle {
  CachedAttr attr;
  FileHandle handle;
};
absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &ctx, InodeId id);

// The directory containing directory `dir`: the parent of the one present
// dentry pointing at it. The root is its own parent. nullopt (unknown) if
// no present dentry for `dir` is cached (see ParentOf, which then
// asks the backing filesystem); NotFound if there is no row for `dir`.
absl::StatusOr<std::optional<InodeId>> CachedParentOf(Context &ctx,
                                                      InodeId dir);

// A name in a directory.
struct NamedIn {
  InodeId parent = 0;
  std::string name;
};
// A present dentry pointing at `id`, if there is one: the name to ask the
// backing filesystem about when `id`'s handle fails with ESTALE (OpenNode).
absl::StatusOr<std::optional<NamedIn>> PresentName(Context &ctx, InodeId id);
// The first directory after `after`, by inode id, that has an unknown name, if
// there is one. No name is read, of which a directory may have very many.
absl::StatusOr<std::optional<InodeId>> NextWithUnknownNames(Context &ctx,
                                                            InodeId after);

// --- Writes (each is one transaction) --------------------------------------

// Records the backing object identified by (stx.stx_ino, backing_gen),
// with attributes from `stx` (now valid) and handle `handle`.
// If that identity already has a row describing the same object -- its
// generation equals backing_gen when both are known (nonzero: 0 means the
// generation could not be read), its stored handle (handle_type and bytes)
// equals `handle`, and its birth time agrees with stx's (BtimesAgree:
// unknown on either side agrees; two known ones, the epoch included, only
// when equal) -- that row is updated.
// Otherwise every row for the same inode number -- the backing filesystem
// recycled the inode number, possibly with the same or no generation -- is
// invalidated, and a new row is
// created with a fresh fuse_gen drawn from ctx.rng (uniformly random, never
// 0), unless a removed record holds the object (ctx.removed): then its
// nodeid gets its row back, with its fuse_gen (row F1632), and the record's
// nodeid is noted there (RemovedIdentities::NoteReinstated). Not
// for the root; see UpsertRoot().
// `snapshot` is the caller's fill, taken before it read `handle` and `stx`.
// If it may not fill the row (CanFill), only the identity is recorded: a row
// that is there takes the handle, keeps every attribute, its link count
// included (a LINK's phase 1 may have raised that since the read, and it must
// not go below the object's: schema.sql, inodes.nlink), and its attributes
// are unknown; a new row is made as below, and then its attributes are
// unknown.
// The caller has held the object open since before it read them, until its
// transaction ends. So no other object has had the inode number since, and a
// row that does not match is an older object's: no removal or create that the
// read overlapped can have put it there.
// `born`: where the object comes from. One that dcfs has just made outside
// every mountpoint name is known to be there, and its create marks it.
enum class Born { kAnywhere, kHere };
absl::StatusOr<UpsertResult> UpsertInode(Context &ctx, CacheFill snapshot,
                                         const FileHandle &handle,
                                         const struct statx &stx,
                                         uint64_t backing_gen,
                                         Born born = Born::kAnywhere);

// Whether `id` is known to be outside every name of mountpoints=
// (Context::mountpoints; schema.sql, inodes.nlink). False without a row.
absl::StatusOr<bool> KnownOutside(Context &ctx, InodeId id);

// How many names of `id` the cache has.
absl::StatusOr<int64_t> CountNamesOf(Context &ctx, InodeId id);
// `stx`, recorded for `id` just now, once more: its first name was recorded
// since, which may show it to be outside. Records nothing if `snapshot` may
// not fill `id`.
absl::Status RecordNamed(Context &ctx, CacheFill snapshot, InodeId id,
                         const struct statx &stx);
// The mode of `id` if it has a row and is not known to be outside.
absl::StatusOr<std::optional<mode_t>> ModeIfNotKnownOutside(Context &ctx,
                                                            InodeId id);
// `id` is not known to be outside any more: its attributes and xattrs go, in
// the caller's transaction.
absl::Status ForgetSide(Context &ctx, InodeId id);

// Updates the root row (id 1) in place with the root's current backing
// identity, attributes and handle. Never creates a row and never changes
// its fuse_gen (always 0). As UpdateAttr, a birth time `stx` does not
// report keeps the row's known one (R2: the start's root check establishes
// the root as FindMatchingRows establishes a row). Only the start calls it,
// with a `snapshot` taken before it read the root: nothing else runs then, so
// a mutation of the root since is an error. (Not CanFill: a root that a
// killed run's last request may still change, IsNeverRecorded, is recorded at
// every start all the same.)
absl::Status UpsertRoot(Context &ctx, CacheFill snapshot,
                        const FileHandle &handle, const struct statx &stx,
                        uint64_t backing_gen);

// Points (parent, name) at `child`, replacing whatever was cached for that
// name (including a negative entry). NotFound if either row is missing.
absl::Status LinkDentry(Context &ctx, InodeId parent, std::string_view name,
                        InodeId child);

// Caches (parent, name) as known-absent. NotFound if `parent` is missing.
absl::Status SetNegative(Context &ctx, InodeId parent, std::string_view name);

// Caches (parent, name) as a refused subvolume boundary: the name exists on
// the backing filesystem but dcfs will not cache across it. Unlike
// SetNegative, this must never be read back as "absent" -- see
// LookupResult::Kind::kRefused. Replaces whatever was cached for that name,
// and records in the same transaction the stub it is served as, replacing
// the name's row: `boundary`'s nodeid and generation (a subvolume's derived
// ones; for a snapshot's placeholder its row's, or the counter's next nodeid
// and a random generation), and `root` (a statx of its root directory) as
// its attributes.
// Returns the stub's id. NotFound if `parent` is missing.
absl::StatusOr<InodeId> SetRefused(Context &ctx, InodeId parent,
                                   std::string_view name,
                                   const struct statx &root,
                                   const BoundaryIdentity &boundary);

// Records whether every entry of `dir` is cached.
absl::Status MarkDirComplete(Context &ctx, InodeId dir, bool complete);

// `dir`'s completeness epoch (directories.epoch): bumped by every write
// that clears its children_complete. 0 if it has no directories row.
absl::StatusOr<int64_t> DirEpoch(Context &ctx, InodeId dir);

// Gives directory `dir` a directories row (children_complete 0) if it has
// none; an existing row, and so its completeness, is left alone. Used when
// a directory is discovered, so that re-discovering an already-populated
// one does not throw its listing away. NotFound if no row for `dir`.
absl::Status EnsureDirectory(Context &ctx, InodeId dir);

// Forgets every dentry of `dir`, positive, negative or refused, whose name
// is not in `names`: after a full listing of the backing directory, those
// names are known not to exist any more. The caller is responsible for
// including a still-refused boundary's name in `names` (it still exists,
// just uncached), so that only a genuinely vanished name is pruned. Inode
// rows are left alone: an object may have other links.
absl::Status PruneDentriesNotIn(Context &ctx, InodeId dir,
                                std::span<const std::string> names);

// Marks `names` in `parent` unknown, leaving every other name (and the
// listing's completeness) alone. Phase 1 of a two-phase mutation: done
// before the backing operation, so that a crash between the two leaves
// "unknown" rather than stale state. NotFound if `parent` is missing.
absl::Status MarkUnknown(Context &ctx, InodeId parent,
                         std::span<const std::string> names);

// Records what a reading of `parent` found of `name`: a listed name, whatever
// its row said. In the caller's transaction; the caller has seen that nothing
// changed the name since. FailedPrecondition as EnsureDentry.
absl::Status SetListed(Context &ctx, InodeId parent, std::string_view name,
                       const ListedAs &listed);

// Gives `name` in `parent` a row that says it is unknown, unless it has a
// row. FailedPrecondition if `parent` has no inode row (the foreign key).
absl::Status EnsureDentry(Context &ctx, InodeId parent, std::string_view name);

// Gives the row of `name` in `parent`, if there is one, a cursor after every
// other's: a listing that is past it comes to it again.
absl::Status MoveDentryToTheEnd(Context &ctx, InodeId parent,
                                std::string_view name);

// Forgets every cached negative or refused dentry of `dir` (each becomes
// unknown and keeps its row: a listing's offsets are rows' numbers, and a
// kernel holding a refused one's nodeid is answered meanwhile) and marks
// `dir` incomplete, leaving its positive dentries alone. For a directory found
// to have changed on the backing filesystem behind dcfs's back (see
// ReconcileAttrs): a new name may have appeared that a negative entry
// would otherwise keep hiding, a refused boundary may no longer be one (or a
// new one may have appeared), but the names already cached positive still point
// at their objects (ForgetPositiveDentries, as a repopulation begins, has any
// that do not probed), and keeping them
// keeps a subdirectory's ".." resolvable meanwhile. Dropping a refused dentry
// here never causes a false "absent" reading (see the identity-model note
// above): `dir` is marked incomplete in the same transaction, so the next
// lookup reads the name and the next readdir the directory, rather than ever
// answering from the gap.
// NotFound if no row for `dir`.
absl::Status ForgetNegativeDentries(Context &ctx, InodeId dir);

// Forgets every name of `dir` that is there, listed ones too: each becomes
// unknown and keeps its row. NotFound if no row for `dir`.
absl::Status ForgetPositiveDentries(Context &ctx, InodeId dir);

// Marks `id`'s cached attributes as not current. NotFound if no row.
absl::Status MarkAttrsUnknown(Context &ctx, InodeId id);

// Unknown on read (row F1630; schema.sql's held_inodes). HoldInode, a cold
// read-only open's, in one transaction: `id`'s held_inodes row, with a
// copy of its attributes if they are current (never a statx: on a cold
// cache one would make the last release clean where the model marks it),
// and its attributes unknown (formal/dcfs_atime.tla, OpenMarkCode).
// HoldInode replaces a row left before, keeping its kind (a written hold
// stays one); nothing if `id` has no inodes row.
absl::Status HoldInode(Context &ctx, InodeId id);
// MarkHeld: an open's hold: the row with no copy (WriterLeavesMarkCode),
// unless `id` has one (its copy stays; a written hold becomes an open's:
// DestroyWriting) or has no inodes row (nothing to hold a row for).
absl::Status MarkHeld(
    Context &ctx, InodeId id,
    sqlite3::Durability durability = sqlite3::Durability::kNormal);
// MarkWrittenHeld: a written hold (row F3014: schema.sql's
// held_inodes.written), with no copy, likewise; in the caller's
// transaction.
absl::Status MarkWrittenHeld(Context &ctx, InodeId id);
// IsHeld: whether `id` has its held_inodes row.
absl::StatusOr<bool> IsHeld(Context &ctx, InodeId id);

// The xattr a mapping's MADV_REMOVE removes on the backing alone (mm/
// madvise.c:madvise_remove's vfs_fallocate; kernel_facts_mapping_test):
// recorded while the file's written hold stands only as MayRecordCapability
// says, and forgotten by an unseen store's recovery (RecoverDirty).
inline constexpr std::string_view kCapabilityXattr = "security.capability";

// What a record of a kCapabilityXattr read from the backing is part of.
enum class CapabilityRecord {
  kFill,    // a population: FillXattr, RecordXattrSet
  kPhase3,  // a mutation's phase 3, whose own row covers what it records
};

// Whether a kCapabilityXattr read of `id`, `present` or absent, may be
// recorded: every record of one asks this. Any may, unless MayBePunched(id).
// Then a present one never: a punch may remove it unseen. An absent one may
// be what a punch left that a power loss undoes, so only where a dirty row
// that no sync point clears too early covers it: a mutation's own, or, in a
// fill, that of a file open for writing. (Not any mutation's row: a sync
// point whose syncfs began before the punch may clear it.)
// formal/dcfs_atime.tla, CapFillable, AbsentCapFillable and Phase3Cap.
bool MayRecordCapability(const Context &ctx, InodeId id, bool present,
                         CapabilityRecord record);

// Records `xattrs`, the whole set read of `id`, complete (ReplaceXattrs),
// but the kCapabilityXattr as unknown where what was read of it, present or
// absent, may not be recorded (MayRecordCapability): a mapping can change
// no other xattr (kernel_facts_mapping_test). That unknown row is marked
// the record's own (schema.sql's xattrs.recorded). Row F3014; ReleaseCap.
// Unguarded, as ReplaceXattrs; in the caller's transaction.
absl::Status RecordXattrSet(
    Context &ctx, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs);

// Whether `id`'s xattr set is recorded whole: complete, no name unknown
// but a kCapabilityXattr RecordXattrSet left unknown (`recorded`). A read
// of a written file could then learn only that a punch removed it, which
// no record may say while it may be punched, so its last release reads
// nothing (ReadReleasedXattrs). Every other write of the row clears the
// mark (ForgetXattr, a recovery), which serves no request. False if `id`
// has no row.
absl::StatusOr<bool> XattrsRecordedWhole(Context &ctx, InodeId id);

// Whether a mapping may still punch a hole in `id` with no request, which
// removes kCapabilityXattr on the backing alone: `id` is a written file,
// whose written hold stands until the kernel's last FORGET: in the
// written-file set (Context::written), or a removed record's object whose
// row ReinstateInode gave back with its written hold and whose settle has
// not put it there yet (RemovedIdentities::Reinstated).
// formal/dcfs_atime.tla, CapFillable's `kh`;
// known_bugs/cap_filled_while_written. DirCacheFS::IsWrittenFile asks this.
bool MayBePunched(const Context &ctx, InodeId id);

// `id`'s held_inodes row: nullopt if none; else the copy, as a CachedAttr
// whose `valid` says whether there is one (only then do its attributes
// mean anything), with the inode's identity. For the last release's
// clean compare (FillReleasedAttrs: ReleaseClean).
absl::StatusOr<std::optional<CachedAttr>> HeldCopy(Context &ctx, InodeId id);

// Ends `id`'s hold: deletes its held_inodes row, if any (EndHeld). In the
// caller's transaction, the one that records the last release.
absl::Status EndHold(Context &ctx, InodeId id);

// Ends `id`'s written hold at the kernel's last FORGET, in the caller's
// transaction, the one that records it (DirCacheFS::ReconcileWritten;
// formal/dcfs_atime.tla, FilledAtForget): the row goes, unless `id` is kept
// for a dead connection (Context::dead_held), whose late close needs it:
// then it stays, an open's.
absl::Status EndWrittenHold(Context &ctx, InodeId id);

// Marks `id`'s dirty row an unseen store's (schema.sql's dirty.reason),
// unless it is a mutation's; in the caller's transaction (the start's late
// close of a written hold: LateClose).
absl::Status MarkUnseenStore(Context &ctx, InodeId id);

// Replaces `id`'s cached attributes with `stx` and marks them current. A
// birth time `stx` does not report keeps the row's known one (the keep rule
// in kAttrAssignments); a reported one, the epoch included, overwrites.
// A time that is no time leaves them unknown. NotFound if no row. Every record
// of attributes (this, UpsertInode's, UpsertRoot's) keeps a directory's or
// symlink's cached atime when it is later than `stx`'s (step 23.8: the stamp
// TouchAtime makes, which the backing filesystem never gets). Its callers
// keep the attributes of a held file unknown (WriteAttrs, the populate's
// fills: MayStoreUnseen in backing.cc).
absl::Status UpdateAttr(Context &ctx, InodeId id, const struct statx &stx);

// For an explicit access time set on a directory or symlink (a SETATTR's
// phase 1, BeginAtimeSet, after the attributes are unknown): drops the
// cached stamp, so that the refresh that follows records the backing
// filesystem's value even if it is the earlier one. No-op for any other
// row, and for a row that holds no times (CachedAttr::times nullopt).
absl::Status DropAtimeStamp(Context &ctx, InodeId id);

// After that SETATTR's syscall failed and left the inode alone: puts the stamp
// phase 1 dropped back, `stamp` being the row's access time read before phase
// 1, on a row still unknown that holds the drop's marker (nothing recorded
// since). The same rows as DropAtimeStamp.
absl::Status RestoreAtimeStamp(Context &ctx, InodeId id, absl::Time stamp);

// What a TouchAtime did.
enum class AtimeTouch {
  kNotDue,  // by the mount's rule, or the source takes none
  kMoved,
  kUnknownAttrs,  // there are no times for the rule to compare
};

// The time that a read at `now` stamps on an object with `times`, by ctx.atime
// (kStrict or kRelative), which is ctx.fine_now's where the change time is
// later than `now` (TouchAtime); nullopt if none is due.
absl::StatusOr<std::optional<struct timespec>> DueAtime(const Context &ctx,
                                                        const RawTimes &times,
                                                        struct timespec now);

// Directory or symlink `id` is read from the cache at `now` (a
// READDIR, READDIRPLUS or READLINK). This records in the cache, in one
// transaction with no syscall, the access time a read on the backing
// filesystem would give it now, by ctx.atime (the kernel's rule for
// relatime: if the cached atime is not after mtime or ctime, or is a day
// old or more), and never writes it to the backing filesystem (UpdateAttr
// keeps it). Only current attributes are touched; a fill's guard is not needed,
// since nothing is read from the backing filesystem. It reads first and takes a
// write transaction only when the atime changes (a compare-and-set on the atime
// it read). NotFound if no row.
// (`now` is ctx.now's. Where the row's change time is later, one with a fine
// time in this tick, the stamp is ctx.fine_now's: as the kernel's, not before
// the change. Not by the modify time, which a program may set to come.)
// `source_stamps` is asked only when a time is due: false, and none is recorded
// (SourceStamps, dcfs/backing.h).
absl::StatusOr<AtimeTouch> TouchAtime(
    Context &ctx, InodeId id, struct timespec now,
    absl::FunctionRef<absl::StatusOr<bool>()> source_stamps);

// Caches `id`'s symlink target. NotFound if no row.
absl::Status SetSymlink(Context &ctx, InodeId id, std::string_view target);

// Replaces `id`'s cached xattrs with exactly `xattrs` and marks the set
// complete. NotFound if no row.
absl::Status ReplaceXattrs(
    Context &ctx, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs);

// Records xattr `name` as present with `value`: phase 3 of Setxattr, with
// the value read back from the backing filesystem. Does not change whether
// the set is complete. NotFound if no row.
absl::Status CachedSetXattr(Context &ctx, InodeId id, std::string_view name,
                            std::string_view value);

// Records xattr `name` as absent: phase 3 of Removexattr (or of a
// Setxattr whose read-back found nothing stored). Does not change whether
// the set is complete. NotFound if no row.
absl::Status CachedRemoveXattr(Context &ctx, InodeId id, std::string_view name);

// Records xattr `name` as unknown (inserting a row if it has none, so this
// holds even while the set is complete): phase 1 of a mutation that is
// about to change it, done before the backing syscall, so that a reader
// meanwhile, a crash, or a failed phase 2 never sees `name`'s old value
// (or its absence) as authoritative. Forgets with it the other name that the
// filesystem shows it under (OtherNameOfXattr). Every other name keeps its
// state; ListXattrs returns nullopt until the name is resolved (by phase 3 or a
// refresh). NotFound if there is no row for `id`.
absl::Status ForgetXattr(Context &ctx, InodeId id, std::string_view name);

// Forgets all of `id`'s xattrs and marks the set incomplete.
absl::Status MarkXattrsUnknown(Context &ctx, InodeId id);

// Invalidates `id` (see the identity model above): deletes the row; every
// dentry pointing at it becomes unknown. Cascades remove its
// directories/symlinks/xattrs rows, its child dentries, and any filesystem
// mounted inside it. `id` must not be the root. NotFound if no row.
absl::Status InvalidateInode(Context &ctx, InodeId id);

// Removes `id` once its backing object is gone (nlink reached 0). The cache
// effect is identical to InvalidateInode(); this name exists so that the
// FUSE layer's call sites say which situation they are handling.
absl::Status DeleteInode(Context &ctx, InodeId id);
// DeleteInode that runs `deleted` once the delete has succeeded (its own
// Transaction, a savepoint inside the caller's, released), before the
// InodeForgotten event: for an event that must follow only a delete that
// happened, and come before the "gone" line InodeForgotten writes.
absl::Status DeleteInode(Context &ctx, InodeId id,
                         absl::FunctionRef<void()> deleted);

// Whether there is any row but the root's.
absl::StatusOr<bool> HasRowBelowRoot(Context &ctx);

// Whether a mutation's mark is there that the start does not carry.
absl::StatusOr<bool> HasDoubtedRow(Context &ctx);

// mountpoints=, at a start (formal/names_below.tla, rule B): the rows that
// the cached names do not show to be outside `names` of SOURCE's root: a
// directory that no way by names leads to from the root past `names`, and
// anything else with more links than names in the others. A row with a
// mutation's mark that is not carried is shown by none of its own names: a
// power loss may have undone what gave it one. Two scans of the cache.
absl::StatusOr<std::vector<InodeId>> ListNotShownOutside(
    Context &ctx, const absl::btree_set<std::string> &names);
// Of each of `ids` all that can change goes: attributes, xattrs, names in it
// and listing. (A symlink's target cannot.) The rows stay, with their marks and
// handles, not known to be outside. One transaction.
absl::Status ForgetSides(Context &ctx, std::span<const InodeId> ids);

// The row of the backing object whose handle, generation and statx these
// are, if the cache has one, whether or not a name leads to it: matched as
// UpsertInode matches (FindMatchingRows), so that a row left from an object
// whose inode number was reused is not taken for it.
absl::StatusOr<std::optional<InodeId>> RowOfBackingObject(
    Context &ctx, const FileHandle &handle, uint64_t backing_gen,
    const struct statx &stx);

// After a run that was killed on this boot over an NFS source: what it was
// changing, of the rows `mutated`, the server may still change
// (HiddenFiles::IsLate). dcfs makes one change at a time, whose objects have
// unknown attributes until it has recorded it; so have files that were open
// for writing, which are taken for such too.
absl::Status NoteLateObjects(Context &ctx, HiddenFiles &hidden_files,
                             std::span<const InodeId> mutated);
// The same of `id`, which has or is to get a name in `dir`, if such a request
// may change names there: it goes by the names, whatever object has them then.
absl::Status NoteNamedInLateDirectory(Context &ctx, InodeId dir, InodeId id);
// Has each of those that are noted known by its nodeid, if the cache has a row
// of it.
absl::Status FindLateRows(Context &ctx, HiddenFiles &hidden_files);

// The rows of the backing inode number `ino`: that object's, and any left from
// objects that had the number before it.
absl::StatusOr<std::vector<InodeId>> RowsOfBackingNumber(Context &ctx,
                                                         uint64_t ino);

// Forgets the name `name` of `parent` and makes `parent`'s listing
// incomplete: the name is unknown, never absent. One transaction.
absl::Status ForgetName(Context &ctx, InodeId parent, std::string_view name);

// Step 23.9: puts back the row of a removed object (DeleteInode'd, its
// nodeid `id` and FUSE generation `fuse_gen` still held by the kernel) that
// was linked into a name again: the backing identity `handle`, `stx` and
// `backing_gen`, its attributes unknown and its row dirty for a mutation
// (a relinked object is a written file: the definition says why), with its
// written hold if `hold` is kWritten. Inside the caller's transaction (the
// caller links the name in it). A row already there for `id` or for the
// same backing identity is a constraint error. It takes no CacheFill: it
// leaves the attributes unknown and only gives a held object its identity
// back. `mark` names `id` (RemovedIdentities::NoteReinstated).
enum class ReinstatedHold {
  // The kernel holds the nodeid, so a mapping of the object may store to
  // it unseen until its last FORGET (row F3014): a written hold.
  kWritten,
  // The kernel's last FORGET of the nodeid came (no mapping of it is left:
  // the kernel sends none while one stands), so no hold.
  kNone,
};
absl::Status ReinstateInode(Context &ctx, const AnswerMark &mark, InodeId id,
                            uint32_t fuse_gen, const FileHandle &handle,
                            const struct statx &stx, uint64_t backing_gen,
                            ReinstatedHold hold);

// --- Fills vs. concurrent mutations (audit-tristate F1) --------------------
//
// A fill reads the backing filesystem and then records what it read as
// present (RefreshAttrs, RefreshXattrs, PopulateDirectory, ...).
// Under the planned coroutine model other requests run while it waits on
// its I/O, so by the time it commits, a mutation may have changed (or be
// changing) the very records it read. The rule: a fill takes a
// CacheFill before its first backing syscall, and may record something
// about inode `id` only if CanFill(ctx, snapshot, id) at commit time, in
// the commit's transaction -- i.e. no mutation of `id` began or ended since
// the snapshot, and none is in flight. Otherwise it caches nothing about
// `id` (the record stays as the mutation left it: unknown while in flight,
// its fresh result once done) and answers its own caller from what it read.
//
// A mutation is a Mutation, from phase 1 (BeginMutation) to End().
// Its phase-3 writes that are not fills themselves (its own dentry
// changes, a read-back value) are made only if Owns(id): no other mutation
// of `id` began since its phase 1, and none other is in flight. Phase-3
// refreshes (RefreshAttrs etc.) run after End(), as ordinary fills.
//
// "Mutation of `id`": `id` is among the ids its phase 1 names (see the
// Begin* functions below), i.e. its attributes, dentries (as a parent),
// symlink target or xattrs change. The granularity is the inode, not the
// record: e.g. a Setxattr in flight also blocks a concurrent attribute fill
// of the same inode, which only costs that fill its caching.

// Snapshot for a fill, taken before its first backing syscall.
CacheFill BeginFill(const Context &ctx);

// Whether nothing is ever recorded of `id`, whose every use asks the backing: a
// directory at or below a mountpoint name (MountpointNames::Below), or what a
// killed run's last request may still change (HiddenFiles::IsLate).
bool IsNeverRecorded(const Context &ctx, InodeId id);

// Whether a fill that took `snapshot` may record something about `id` now: not
// if IsNeverRecorded.
bool CanFill(const Context &ctx, CacheFill snapshot, InodeId id);
// Whether no mutation of `id` has begun or ended since `snapshot`.
bool NoMutationSince(const Context &ctx, CacheFill snapshot, InodeId id);

// A mutation between its phase 1 and its end (see above). Move-only; the
// destructor calls End() if it has not been called.
class Mutation {
 public:
  Mutation(Mutation &&other) noexcept;
  Mutation &operator=(Mutation &&other) = delete;
  Mutation(const Mutation &) = delete;
  Mutation &operator=(const Mutation &) = delete;
  ~Mutation();

  // FillGuards::seq at its phase 1.
  uint64_t BeganAt() const { return ids_.empty() ? 0 : ids_.front().second; }

  // Whether this mutation's phase 3 may write `id`'s records itself (see
  // above). False after End(), and for an id it does not name.
  bool Owns(InodeId id) const;

  // Every object it may change. None after End().
  std::vector<InodeId> Ids() const;

  // The end of the mutation (after its phase-3 writes, before its phase-3
  // refreshes): it is no longer in flight. Idempotent.
  void End();

 private:
  friend absl::StatusOr<Mutation> BeginMutation(
      Context &ctx, std::span<const InodeId> ids,
      absl::FunctionRef<absl::Status()> body, DirtyNeeds needs,
      std::span<const InodeId> crossing);
  friend Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids);
  explicit Mutation(Context *absl_nonnull ctx) : ctx_(ctx) {}

  Context *absl_nonnull ctx_;
  // Each (distinct) id with FillGuards::seq at this mutation's phase 1.
  std::vector<std::pair<InodeId, uint64_t>> ids_;
  // True after BeginMutation announced MutationBegun. A guards-only
  // Mutation leaves this false, so its End is no phase-1 event.
  bool phase1_ = false;
};

// The end of the writes the kernel made through a writable open of `id`
// (DirCacheFS::Release of the last one), which began with that open's
// phase 1 (DirCacheFS::BeginWriting, a BeginAttrChange that ends at once:
// while the open lasts, ctx.open_for_write rather than an in-flight
// mutation keeps the attributes unknown). A guard event like a mutation's
// End(): it advances the clock and touches `id`, so that a snapshot taken
// while the open was outstanding -- a fill's, which may have read the
// attributes before the last writes, or a sync point's (BeginSync), whose
// syncfs may have begun before them -- can no longer record or clear
// anything about `id`. Must come before the release records anything, with
// no suspension point between it and the removal of `id` from
// ctx.open_for_write.
void EndWrites(Context &ctx, InodeId id);

// Guarded fills: each writes (in one transaction) only if
// CanFill(ctx, snapshot, id), and returns whether it did.
// UpdateAttr:
absl::StatusOr<bool> FillAttr(Context &ctx, CacheFill snapshot, InodeId id,
                              const struct statx &stx);
// RecordXattrSet:
absl::StatusOr<bool> FillXattrs(
    Context &ctx, CacheFill snapshot, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs);
// SetXattr (a value) or RemoveXattr (nullopt):
absl::StatusOr<bool> FillXattr(Context &ctx, CacheFill snapshot, InodeId id,
                               std::string_view name,
                               std::optional<std::string_view> value);
// SetSymlink:
absl::StatusOr<bool> FillSymlink(Context &ctx, CacheFill snapshot, InodeId id,
                                 std::string_view target);

// --- The durable dirty set (see schema.sql's `dirty` table) --------------

// Phase 1 of a mutation: runs `body` (the "mark unknown" writes) and records
// `ids` -- every inode whose cached attributes, dentries (as a parent),
// symlink target or xattrs the mutation is about to change -- in the dirty
// set, in ONE transaction that is durable (sqlite3::Durability::kSync, a WAL
// fsync) before this returns, so before the caller's backing syscall. After
// a power loss, whatever the backing filesystems kept of the syscall, the
// database then either has these ids dirty (startup recovery forgets their
// cached state) or the syscall had not been issued yet.
//
// If every id is already in ctx.dirty.durable (already durably dirty since
// the last sync point), the transaction commits at the default durability
// instead: recovery would forget all of those ids' state anyway, so nothing
// `body` writes needs to survive a power loss. Must not be called inside a
// transaction (a kSync commit cannot nest).
//
// On success the mutation is in flight on `ids` (see Mutation) until the
// returned Mutation ends.
//
// Each row says it needs `needs` at least (DirtyNeeds), or kWritten for a
// file the kernel may store to with no request (row F3025: a sync step that
// covers what dcfs saw change does not cover those stores).
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       absl::FunctionRef<absl::Status()> body,
                                       DirtyNeeds needs = DirtyNeeds::kChanged,
                                       std::span<const InodeId> crossing = {});

// A Mutation of `ids` that only moves the fill guards: no transaction and
// no dirty row, so it cannot fail. Right when the object has no row, when
// the change leaves every row true, or when a row may go on saying the old
// value (an access time dcfs puts on the source: StampOnSource). It sends
// no MutationBegun: that event is a phase 1, which a trace and its
// validator take as one.
Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids);

// The phase 1 of each mutation kind, as DirCacheFS runs it: each is one
// BeginMutation() naming exactly the inodes the mutation changes.
//
// Each marks only the names it changes unknown (MarkUnknown); every other
// name keeps its state, and so does the directory's completeness.
//
// Create/Mknod/Mkdir/Symlink of (parent, name): marks `name` unknown and
// `parent`'s attributes unknown (its mtime/ctime, and for a mkdir its
// nlink, are about to change). Dirty: parent. (The new child's row is
// created, and made dirty, by phase 3: RecordNewChild.)
absl::StatusOr<Mutation> BeginCreate(Context &ctx, InodeId parent,
                                     std::string_view name);
// Unlink/Rmdir of (parent, name) -> child: marks `name` unknown, and both
// attribute sets unknown. Dirty: parent, child.
//
// The caller resolved `child` before. The unlinkat removes whatever `name`
// holds when it runs, which is `child`: the kernel holds parent's lock
// across the request, and only a change of parent's entries, which takes
// it, could change what `name` holds. So phase 1 verifies nothing and
// refuses nothing; it fails only if the database does.
absl::StatusOr<Mutation> BeginRemove(Context &ctx, InodeId parent,
                                     std::string_view name, InodeId child);
// Rename of (parent, name) to (newparent, newname), planned (PlanRename) from
// what the two names hold: marks both names unknown, and the attributes of
// what the plan says the rename changes. Dirty: the same (plan.changed).
//
// The caller resolved the two objects before; phase 3 links the names to them.
// They are what the names hold, as for BeginRemove: the kernel holds both
// parents' locks across the request. Phase 1 fails only if the database
// does.
// `crossing`: as BeginMutation's.
absl::StatusOr<Mutation> BeginRename(Context &ctx, InodeId parent,
                                     std::string_view name, InodeId newparent,
                                     std::string_view newname,
                                     const RenamePlan &plan,
                                     std::span<const InodeId> crossing = {});
// Link of src as (newparent, newname): marks `newname` unknown, and the
// attributes of newparent and src unknown. Dirty: newparent, src.
absl::StatusOr<Mutation> BeginLink(Context &ctx, InodeId src, InodeId newparent,
                                   std::string_view newname,
                                   std::span<const InodeId> crossing = {});
// The side-effect xattrs an attribute change's phase 1 makes unknown
// (DirCacheFS's side-effect xattrs). `changed`, which the change may give
// any value, are forgotten; `removed`, which it can only take away, unless
// held absent: absent stays true, so needs no forget and no read-back
// (docs/design.md, "Side-effect names"; formal/dcfs_atime.tla: CapPhase1).
// Read in phase 1's own transaction, so no record of the name comes
// between. `forgotten`, if given, receives the names forgotten, changed
// first, each with its other name (OtherNameOfXattr): the ones phase 3 reads
// back.
struct SideEffectXattrs {
  std::span<const std::string_view> changed;
  std::span<const std::string_view> removed;
  std::vector<std::string_view> *absl_nullable forgotten = nullptr;
};
// A SETATTR that sets the access time of `id`: BeginAttrChange, with the
// stamp dropped (DropAtimeStamp) in the same phase 1, once the attributes
// are unknown: a make-unknown write, which then holds whatever phase 3
// does (row F1513, review F3: a drop in phase 3 rolls back with it).
absl::StatusOr<Mutation> BeginAtimeSet(Context &ctx, InodeId id,
                                       const SideEffectXattrs &xattrs = {});
// Setattr, fallback Write, Fallocate and CopyFileRange of `id`: marks its
// attributes unknown, and its side-effect `xattrs` as SideEffectXattrs
// says. Dirty: id.
absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &xattrs = {});
// A listing or a probe of `directory` found a hidden name of the file with the
// inode number `ino` that an earlier run left: marks the attributes of the
// file's row, if any, unknown, whose count may have the name, and has CanFill
// refuse what was read of the file before, which may too. Dirty: both. It is no
// change: what the caller read of the directory is recorded as it would be
// without.
absl::Status MarkHiddenNameFound(Context &ctx, InodeId directory, uint64_t ino);
// A change that dcfs makes for itself to a hidden name of the file with the
// inode number `ino` in `directories` (dcfs/hidden_names.h): marks their
// attributes and the file's, if it has a row, unknown. Dirty: the same.
absl::StatusOr<Mutation> BeginHiddenNameChange(
    Context &ctx, std::span<const InodeId> directories, uint64_t ino);
// A writable open of `id` (DirCacheFS::BeginWriting): BeginAttrChange, and
// in the same phase 1 the copy in its held_inodes row, if any, forgotten
// (formal/dcfs_atime.tla, FOpenW): the writes move the attributes, so the
// last release must not find them unchanged. Dirty: id.
absl::StatusOr<Mutation> BeginWrites(Context &ctx, InodeId id,
                                     const SideEffectXattrs &xattrs);
// Setxattr/Removexattr of `name` on `id`: ForgetXattr(name) (only that
// name unknown) and marks the attributes unknown (the syscall bumps
// ctime). Dirty: id.
absl::StatusOr<Mutation> BeginXattrChange(Context &ctx, InodeId id,
                                          std::string_view name);

// Adds `ids` to the dirty set at the default durability, inside the
// caller's transaction if any, a new row stamped with the next value of
// Context::dirty.seq (a sync point already running keeps it: a row added
// after BeginSync advances no fill guard). For phase 3 of a mutation that
// creates a row (the new row is dirty too, and cannot exist in any state of the
// database where this insert does not), and for a fill that inserts a row
// under a directory with a mutation's mark (step 23.11: born dirty, see
// RecordChild). Does not add to ctx.dirty.durable: a caller that
// knows the mark is durable whenever the row is (RecordNewChild,
// for a row its own transaction inserted) adds it there itself.
absl::Status MarkDirty(Context &ctx, std::span<const InodeId> ids,
                       DirtyNeeds needs = DirtyNeeds::kChanged);

// Step 23.8: adds `id` to the dirty set as an atime-only row (a row that
// stands for a regular file's access time, which the backing filesystem
// changes on its own reads and writes back lazily: schema.sql), unless it is
// there already (a mutation's stays one), at the default durability, inside
// the caller's transaction if any. Context::dirty.atime becomes true, .any
// does not: such a row does not make a sync point run. Then advances the
// fill guards for `id`, so that a sync point that began before this record
// keeps the row (ClearDirty), and so that a mutation in flight does not
// record in its phase 3 attributes read before the reads this record
// stands for (formal/dcfs_atime.tla, HeldFillMarkCode: fm.seq advances).
// The caller: the last release's record (FillReleasedAttrs), unless clean.
absl::Status MarkAtimeDirty(Context &ctx, InodeId id);
// MarkAtimeDirty's row alone, with no guard advance: the release of a file
// kept for a dead connection (Context::dead_held), whose guard DeadGone
// advances before anything can record it current again (formal/
// dcfs_atime.tla, HeldFillMarkCode: no touch while `dheld`).
absl::Status MarkAtimeRow(Context &ctx, InodeId id);
// The rows that are old enough for a sync point: those with a seq at most these
// (DirtyAges), for an access time's row and for any other.
struct DirtyBounds {
  uint64_t mutation = 0;
  uint64_t atime = 0;
};
// Whether the kernel may be writing to `id` now, or still may for a mount that
// is gone, or its hold has no row, or a hidden name of a removed file makes
// what is recorded of it wrong after a crash (HiddenFiles::Marked): no sync
// point clears its row, whatever its steps (formal/dcfs_sync.tla,
// SyncKeepsWriting), nor does the row drive one.
bool IsKept(const Context &ctx, InodeId id);
// A change: a mutation's row that a sync point can clear is in the dirty table,
// or one is no longer kept: Context::dirty.any, and the oldest such row's seq
// if there was none.
void NoteMutationRow(Context &ctx);
// `mutation`'s syscall succeeded, and must have started a journal handle
// (DirtyState::proved_at).
void NoteProof(Context &ctx, const Mutation &mutation);
// The seqs of the oldest rows that may drive a sync point, a mutation's and an
// access time's; 0: none.
struct OldestDirty {
  uint64_t mutation = 0;
  uint64_t atime = 0;
};
// The oldest rows that a point may clear, of those with a seq past these.
absl::StatusOr<OldestDirty> FindOldestDirty(Context &ctx,
                                            const DirtyBounds &past = {});
// Of the rows there are, those that drive a sync point from now on, the oldest
// first: the others wait for a change (Context::dirty.some_left_out).
absl::Status SetDriving(Context &ctx, const OldestDirty &driving);
// Context::dirty.any and .atime, and their seqs, for the table as it is.
absl::Status RecountDirty(Context &ctx);
// The same but for the rows that a point has `tried`.
absl::Status RecountUntried(Context &ctx, const DirtyBounds &tried);
// Rows have gone: what drove a point does still, if any row is left.
absl::Status RecountCleared(Context &ctx);
// When the sync timer is to come for the oldest rows that drive a point, as for
// ones made `now` if none knows their age; InfiniteFuture if no row does.
absl::Time SyncTimerDue(Context &ctx, absl::Time now);

// What a sync point of fsyncs asks of the dirty table (SyncPoint, in
// dcfs/sync_point.h), a row at a time, so that it never holds the dirty set
// in memory (docs/rules/design/bounded-memory.md).

// Tells the ages of the dirty rows (Context::dirty.ages) when the table's clock
// last moved: before they are asked.
void NoteDirtyAges(Context &ctx);
// The rows as old at `now` as the kernel's writeback waits for their kind.
DirtyBounds OldEnough(const Context &ctx, absl::Time now);
// schema.sql's dirty.reason.
enum class DirtyReason : int8_t { kMutation, kAtime, kStore };
struct DirtyRow {
  InodeId id = 0;
  uint32_t mode = 0;  // 0: the row outlived its inode.
  DirtyNeeds needs = DirtyNeeds::kChanged;
  uint64_t seq = 0;
  DirtyReason reason = DirtyReason::kMutation;
};
// Which rows of a stretch: of directories changed since their create; of
// directories; of anything else that has not failed; of written files; or all
// that have not failed.
enum class DirtyKind {
  kChangedDirectories,
  kDirectories,
  kOthers,
  kWritten,
  kAll,
};
// A stretch of the dirty table, the rows in (after, last].
struct DirtyStretch {
  InodeId after = 0;
  InodeId last = 0;
  bool is_the_rest = false;  // There is no row past it.
};
// The stretch of the first `most` rows past `after`.
absl::StatusOr<DirtyStretch> StretchPast(Context &ctx, InodeId after, int most);
absl::StatusOr<std::vector<DirtyRow>> NextDirty(Context &ctx,
                                                const DirtyStretch &stretch,
                                                DirtyKind kind);
// Whether a new object, not changed since its create, is among them.
absl::StatusOr<bool> HasNewObject(Context &ctx, const DirtyStretch &stretch);
// The new objects among them made before `before`, whose directory has had no
// row at some moment since: its fsync brought them with it (formal/
// writeback.tla, SweepsCreated, BornWithName). ClearCoveredNew removes the rows
// ListCoveredNew has just found.
absl::StatusOr<std::vector<InodeId>> ListCoveredNew(Context &ctx,
                                                    const DirtyStretch &stretch,
                                                    uint64_t before);
absl::Status ClearCoveredNew(Context &ctx, const DirtyStretch &stretch,
                             uint64_t before, std::span<const InodeId> found);
// Whether the cache knows a directory that holds `id`, and the oldest
// mutation's row of those that it knows (DirtySince).
struct Holders {
  bool known = false;
  uint64_t dirty_since = 0;
};
absl::StatusOr<Holders> HoldersOf(Context &ctx, InodeId id);
// What stands for the seq of a directory's failed row: no name it holds is
// durable, whatever the row's age (known_bugs/writeback_dir_failed_forgotten).
inline constexpr uint64_t kFailedDirectory =
    std::numeric_limits<uint64_t>::max();
// The seq of directory `id`'s mutation row; 0: none. A row keeps the seq it was
// made with until it goes, so that every name the directory had when the
// table's clock said less is durable.
absl::StatusOr<uint64_t> DirtySince(Context &ctx, InodeId id);
// Taken as a point begins, and just before an object's fsync.
struct ObjectSnapshot {
  CacheFill fills;
  uint64_t seq = 0;  // Context::dirty.seq then.
};
ObjectSnapshot BeginObjectSync(const Context &ctx);
// `id`'s own fsync, begun after `before`, has returned 0: removes its row,
// unless a mutation of it began or ended since (CanFill). Whether it did.
absl::StatusOr<bool> ClearSynced(Context &ctx, const ObjectSnapshot &before,
                                 InodeId id);
// Removes the rows of objects found durable by another's sync, but for those
// that a hidden name keeps (IsKept), which are rows of now.
absl::Status ClearCovered(Context &ctx, std::span<const InodeId> ids);
// An fsync of the file `id`, dcfs's or a program's, was told that its data
// could not be written: its row, made now if there is none, stays until
// another boot shows what the disk has (DirtyNeeds::kFailed; formal/
// writeback.tla, MarksFailed). Another mount does not: the superblock may be
// the one that failed. If the database refuses it, that is remembered
// (DirtyState::unrecorded_failures) for RecordFailures.
// `error` is what it was told, which the kernel then tells no descriptor of
// dcfs's again: dcfs tells the opens (TellWriteError).
absl::Status MarkSyncFailed(Context &ctx, InodeId id, int error);
// MarkSyncFailed's part for the row alone: no open is told of an error.
absl::Status MarkFailed(Context &ctx, InodeId id);
// ... and of every dirty directory, after a crash of the daemon where its fsync
// may have been told of a failure (FsyncTellsOnce) that it had not marked yet
// (formal/known_bugs/writeback_dir_crash_forgets_failed; a written file's row
// is marked by ReviseNeeds).
absl::Status MarkDirectoriesFailed(Context &ctx);
// WriteError's rule for `id`: what an open made now starts from; and the errno
// that the fsync of one that has got as far as `seen` is told, 0 if none. While
// nobody has been told, the row says so (dirty.untold), so that the first fsync
// after a restart is; a crash of the daemon between the two can lose that.
uint64_t SampleWriteError(const Context &ctx, InodeId id);
int TellWriteError(Context &ctx, InodeId id, uint64_t &seen);
// MarkSyncFailed's part for the opens alone: of a file with no name left, whose
// row goes with its last open.
void NoteWriteError(Context &ctx, InodeId id, int error);
// The errno that nobody has been told of yet, 0 if none: what each close is
// told where one is (BackingFilesystem::flushes_at_close), as natively.
int UntoldWriteError(const Context &ctx, InodeId id);
// (dirty.fuse_gen; docs/design.md, "Identity model") Before `id` gets a new
// row, of generation `fuse_gen`, in the caller's transaction: what is kept by
// nodeid alone and outlives a row must be of the same object. Drops it if the
// row that went last under `id` had another generation: the dirty row, which
// stood for an object that is gone, with a failure it still had to tell of. (A
// trigger of the insert drops a row that only the database knows of.)
// What is only known of an object, and can be asked again, goes in either case.
absl::Status StartClean(Context &ctx, const AnswerMark &mark, InodeId id,
                        uint32_t fuse_gen);

// Notes that the kernel, if it holds the nodeid `id`, whose row goes, has the
// generation `fuse_gen` of it (Context::held_generations). InvalidateInode
// does. `mark` names `id`.
void NoteHeldGeneration(Context &ctx, const AnswerMark &mark, InodeId id,
                        uint32_t fuse_gen);
// The kernel has been told of `id` again, or has forgotten it: no generation
// of it is kept. `mark` names `id`.
void ForgetHeldGeneration(Context &ctx, const AnswerMark &mark, InodeId id);
// Records that `id` is at `name` in SOURCE's root, if that name is a mountpoint
// (Context::mountpoints). Callers pass only names of the root, and an object's
// id.
absl::Status NoteInRoot(Context &ctx, std::string_view name, InodeId id);
// For a root name recorded in a transaction that the caller will end.
absl::Status NoteInRoot(Context &ctx, const AnswerMark &mark,
                        std::string_view name, InodeId id);
// No open of `id` is left.
void EndWriteErrors(Context &ctx, InodeId id);
// The same for every written file, once a syncfs has failed: it does not say
// for whose data, and the file's own fsync may then say nothing (Linux 6.12
// with ext4, sometimes; formal/writeback.tla, SyncfsFailureMarks). One that a
// mapping may still store to too, though it has no row (HeldMarked).
absl::Status MarkWrittenFailed(Context &ctx);
// Records what the two could not. Until it succeeds no sync point syncs a
// thing (SyncPoint::Step) and no stop is an orderly one (FinishRun), after
// which the next start doubts every written file (formal/writeback.tla,
// Unrecorded).
absl::Status RecordFailures(Context &ctx);
// Advances the fill guards for `id` (as a mutation's end does): a fill or
// a sync point whose snapshot came before cannot record it or clear its
// row. DeadGone's (DirCacheFS::CheckDeadConnections).
void AdvanceGuard(Context &ctx, InodeId id);

// Whether `id` is in the dirty set (either reason).
absl::StatusOr<bool> IsDirty(Context &ctx, InodeId id);
// Whether `id` is in the dirty set for a mutation (a row that is not
// atime-only). Inside the caller's transaction if any.
absl::StatusOr<bool> HasMutationMark(Context &ctx, InodeId id);
// Whether `id` is in the dirty set by a row that the last run carried from an
// orderly stop and never marked again (schema.sql, dirty.carried).
absl::StatusOr<bool> IsCarried(Context &ctx, InodeId id);

// The names of each directory, in the order they were made.
using NamesByDirectory = absl::btree_map<InodeId, std::vector<std::string>>;

// The rows RecoverDirty is about to forget (none is carried: CarryDirty),
// read before it, each list in the order of the ids. (Startup puts the two it
// reads the backing for in the order of the backing's inode numbers.)
struct RowsToRecover {
  // A mutation's rows: all of each is forgotten, and the start probes them.
  std::vector<InodeId> mutated;
  // Those of `mutated` that are directories with a complete listing.
  std::vector<InodeId> listed;
  // The atime-only rows, of which the attributes alone are forgotten.
  // StartRun adds the files that were held (ListHeld), whose attributes are
  // unknown as well.
  std::vector<InodeId> accessed;
  // The names that RecoverDirty makes unknown (ListNamesToForget).
  NamesByDirectory names;
  // Whether the last run died on this boot (LastRun::kDied).
  bool last_run_died = false;
};
// All of it but `names`.
absl::StatusOr<RowsToRecover> ListRowsToRecover(Context &ctx);

// The names that RecoverDirty(ctx, dead_open) is about to make unknown, or to
// delete with their directory's others: those of what a mutation's row stands
// for. Read before it, as afterwards nothing tells them from a name that was
// unknown already, which is nobody's loss (an interrupted listing leaves
// thousands).
absl::StatusOr<NamesByDirectory> ListNamesToForget(Context &ctx,
                                                   bool dead_open);

// A sync point (SyncBacking) in two halves, around its syncfs(2)
// calls. The rule it keeps (formal/ finding sync_during_mutation): a dirty
// row may be removed only by a sync point whose syncfs began after every
// backing syscall the row stands for had returned. A mutation's syscall
// comes after its phase 1 and before its End(), so a mutation of `id` that
// was in flight at any moment between the start of the syncfs and the
// clear may have issued its syscall too late for the syncfs to cover it;
// its row must stay (until the next sync point). Under today's single
// thread no mutation runs during a sync point; under coroutines one can
// run while the sync point waits on syncfs, or the sync point can run
// while a mutation waits on its syscall.
//
// The same holds for the writes the kernel makes through a writable open,
// which dcfs never sees: they lie between the open's phase 1 and the last
// writable release (EndWrites), so an inode open for writing at any moment
// between the start of the syncfs and the clear keeps its row too.
//
// Not so for the reads the kernel makes through a read-only open (step
// 23.8): the backing filesystem changes the access time for them in
// memory, but a held file's attributes are unknown until its last
// release, whose record marks the row dirty again and touches it unless
// nothing changed (formal/dcfs_atime.tla, HeldFill).
//
// BeginSync, just before the first syncfs: the fill guards' clock, the
// dirty table's clock (the rows in it now are those with seq at most this)
// and the inodes open for writing now (ctx.open_for_write). Reads no row:
// its size is that of the open files, whatever the dirty set's
// (docs/rules/design/bounded-memory.md).
struct SyncSnapshot {
  CacheFill fills;
  uint64_t seq = 0;  // Context::dirty.seq then.
  std::vector<InodeId> open_for_write;
};
SyncSnapshot BeginSync(Context &ctx);

// ClearDirty, once every syncfs succeeded: removes, in one transaction, each
// row that was in the table at BeginSync (seq <= synced.seq) unless its
// inode
//  - is in `keep` (the inodes open for writing now, which the kernel may
//    still be changing: see SyncBacking),
//  - or was open for writing at BeginSync (synced.open_for_write: its last
//    writes may have come after the syncfs began; with EndWrites this is a
//    backstop, since a release after BeginSync also fails the next test),
//  - or a mutation of it began or ended since BeginSync or is in flight, or
//    its writable open ended since, or a last release recorded it since,
//    not clean (MarkAtimeDirty) (!CanFill(ctx, synced.fills, id)).
// Rows added after BeginSync (by a phase 1, by MarkDirty in a phase 3, by
// MarkAtimeDirty) have a seq past synced.seq, so they stay too. A kept row
// keeps its reason, and takes a new seq. Reads no row to decide: the
// memory it holds is the open files' and the fill guards'.
// Recomputes Context::dirty.any and .atime.
// If `cleared` is not null, it receives the number of rows removed (for the
// sync point's log line).
absl::Status ClearDirty(Context &ctx, const SyncSnapshot &synced,
                        std::span<const InodeId> keep,
                        int64_t *absl_nullable cleared = nullptr);

// Startup recovery after an unclean shutdown, in one transaction: for every
// inode in the dirty set whose row is not carried (CarryDirty,
// UncarryDirty), marks its attributes unknown, forgets its xattrs
// (rows deleted, set incomplete) and symlink target, forgets every dentry
// in it and marks its listing incomplete if it is a directory (a lost
// backing change may have added names nothing cached), and marks every
// dentry pointing at it unknown (its name may have changed); for an
// atime-only row (step 23.8), only its attributes unknown. Inode rows are
// kept, so NFS handles still resolve (and are verified when next opened).
// The dirty set is kept until a sync point's syncfs and ClearDirty (step
// 12.6b): the crashed run's backing changes may not be durable yet, and the
// start probes the same rows (Startup), so a crash during
// recovery leaves them all to the next start. Returns how many entries it
// recovered. With `dead_open` (a FUSE connection of an earlier run
// lives), first, in the same transaction, committed durably: every inode
// with a held_inodes row gets a mutation's row, every regular file with a
// mutation's row gets a held_inodes row, and every held_inodes row is an
// open's with no copy (formal/dcfs_steps.tla, DeadOpenRow;
// known_bugs/dead_open_unmarked, dead_open_keeps_written_kind). An unseen
// store's row (schema.sql's dirty.reason) forgets the attributes and
// kCapabilityXattr, an access time's the attributes alone.
// Precondition of `dead_open`: no dirty row is carried (StartRun runs
// UncarryDirty whenever a dead connection lives, and never CarryDirty with
// it); a carried held row would keep its carried flag through the mark.
absl::StatusOr<int64_t> RecoverDirty(Context &ctx, bool dead_open = false);
// What the rows need after the last run (dirty.needs), once the start has made
// its own rows (CloseHolds). Of its own transaction: a start that dies before
// it does it all again.
enum class LastRun {
  kStopped,      // in order, on this boot: nothing changes
  kDied,         // on this boot
  kAnotherBoot,  // however it ended
};
// `same_instance`: the source is the mount it was. Another shows a page cache
// of its own, with no error of an earlier one's to tell a program of, so none
// that was still untold is told (dirty.untold), as natively. (But a superblock
// that another mount kept has them still: the first fsync there hears nothing.)
absl::Status ReviseNeeds(Context &ctx, LastRun last, bool same_instance);

// The start that trusts the dirty set the last run left (StartRun: a clean
// stop on this boot over this instance of the backing filesystem): what
// RecoverDirty does to the table's clock and the flags, and nothing else.
// The rows stay as they are, for a sync point to clear, and are marked
// carried until a mutation marks their inode again, so that a start after a
// crash of this run alone recovers only what it touched
// (formal/dcfs_steps.tla, CarriedAcross). Returns how many there are.
absl::StatusOr<int64_t> CarryDirty(Context &ctx);

// At a start whose SOURCE may map ids otherwise than the last one's: every
// owner and group, and so all attributes, are unknown, and so is the value of
// every xattr (an ACL and a file capability have ids in them), and each refused
// name, whose stub's row has an owner. The other names, the
// marks, the link counts and the times stay: the times of a directory and a
// symlink are the only record of what dcfs stamped. In the caller's
// transaction.
absl::Status ForgetEveryOwner(Context &ctx);

// Makes the attributes of every regular file unknown, in the caller's
// transaction.
absl::Status ForgetEveryFilesAttrs(Context &ctx);

// Before RecoverDirty, at a start that may trust no row (another boot,
// another instance of the backing filesystem, or a dead connection alive):
// no row is carried any more. In a commit of its own: a crash after it only
// makes the next start recover more.
absl::Status UncarryDirty(Context &ctx);

// A held_inodes row: its inode, and whether it is a written hold.
struct HeldRow {
  InodeId id = 0;
  bool written = false;
};

// The held_inodes rows, in inode order: at the start, the holds the last
// run left (a crash, a stop with files still open, or a file written and
// not yet forgotten by the kernel), for the late close (StartRun).
absl::StatusOr<std::vector<HeldRow>> ListHeld(Context &ctx);

// The inodes with both an open's held_inodes row (not a written hold) and
// a mutation's dirty row, in inode order: a writer's hold the stop leaves,
// which makes it unclean (FinishRun; formal/dcfs_steps.tla, StopKeepsF).
absl::StatusOr<std::vector<InodeId>> ListHeldMutationRows(Context &ctx);

// An unknown name of a directory, with the ListDir cursor of its row: a listing
// that goes past it goes on from there.
struct UnknownRow {
  int64_t cursor = 0;
  std::string name;
};
// The first `limit` unknown names of `dir` after `cursor`, in ListDir's order:
// those that a listing of `of` must probe (ListingState), so without the listed
// ones for kNames.
absl::StatusOr<std::vector<UnknownRow>> ListUnknownRows(
    Context &ctx, InodeId dir, int64_t cursor, int64_t limit,
    ListingOf of = ListingOf::kObjects);

// How many rows the dirty table holds, of either kind: a scan of the table,
// for a log line or recovery's count.
absl::StatusOr<int64_t> CountDirtyRows(Context &ctx);

// A start on the instance of the backing that the last run had (StartRun; for
// another see DoubtUnlinkedRows), after RecoverDirty: deletes every
// non-directory row whose recorded link count is 0 and that no present
// dentry names -- an unnamed O_TMPFILE file, or an unlinked file dcfs still
// had open, whose last release never came (a crash, or a DESTROY with files
// still open: SIGTERM, a lazy unmount). Reads only the rows the partial
// index inodes_unlinked holds. The
// row-lifetime rule deletes such a row at that release; after a crash the
// object is gone (or unreachable through dcfs), and a row deleted wrongly
// only costs a re-probe -- which gives the object a new nodeid, so an NFS
// handle to the old one gets ESTALE. Directories are left (a removed one's
// row goes at once). Returns how many rows went. One transaction.
absl::StatusOr<int64_t> ForgetUnnamedRows(Context &ctx);

// A start after a reboot, or over another instance of the backing: a power loss
// may have undone the removal that a recorded link count of 0 stands for. So of
// each such row the count is unknown from now on, and the attributes: no start
// deletes it by its count, and it is not known to be outside (KnownOutside), as
// its link may have been below a mountpoint name. The start's probe asks those
// that are dirty by their handles; of the others the removal is on the disk.
absl::Status DoubtUnlinkedRows(Context &ctx);

// Phase 3 of a removal that happened, of an object that cannot be read: one
// link off the row's count, whatever its attributes (schema.sql,
// inodes.nlink). Inside the caller's transaction.
absl::Status CountLinkOff(Context &ctx, InodeId id);

}  // namespace dcfs

#endif  // DCFS_METADATA_CACHE_H_
