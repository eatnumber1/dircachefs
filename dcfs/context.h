// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_CONTEXT_H_
#define DCFS_CONTEXT_H_

#include <linux/limits.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/random/bit_gen_ref.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/file_clock.h"
#include "bedrock/proc_status.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache.h"
#include "dcfs/change_clock.h"
#include "dcfs/dirty_ages.h"
#include "dcfs/disk_wait.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/interrupted_readings.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/reply_attr.h"
#include "dcfs/write_error.h"
#include "dcfs/written_files.h"
#include "fusewire/proc_dir.h"

namespace dcfs {

class CacheMark;

// What has to be made durable before a dirty row may go (schema.sql's
// dirty.needs, which holds the numbers): a later value covers the earlier
// ones, and a row's only rises.
enum class DirtyNeeds : int8_t {
  kCreated = 0,  // the directory that holds the new object
  kChanged = 1,  // the object
  kWritten = 2,  // the object, whose data may have grown it
  kFailed = 3,   // nothing can: an fsync of it failed
};

// In-memory bookkeeping for the durable dirty set (the `dirty` table; see
// schema.sql and docs/design.md, "The write-through protocol"). Only
// BeginMutation, MarkDirty, ClearDirty and RecoverDirty change it.
struct DirtyState {
  // Whether the dirty table may hold a mutation's row (schema.sql's
  // dirty.reason) that a sync point can clear: not one kept for a dead
  // connection (Context::dead_held; row F3020). Conservatively true until
  // startup recovery or a sync point has emptied it; lets the periodic sync
  // (PeriodicSync::RunDueSyncPoint) skip idle periods without a query per
  // request. These rows drive a sync point once the oldest is old enough
  // (any_seq); an access time's row once older than the dirtytime expiry.
  bool any = true;
  // Whether it may hold an access time's row (MarkAtimeDirty), likewise
  // conservative. (An unseen store's row, MarkUnseenStore, has no flag: it
  // drives nothing, schema.sql's dirty.reason.)
  bool atime = true;
  // The dirty table's clock (its `seq` column): the last value a row took.
  // Advanced by every insert into the table (MarkAtimeDirty, and every
  // mutation's mark: BeginMutation, MarkDirty), which stamps a new row with
  // it, and by ClearDirty, which stamps the rows it keeps. A sync point's
  // snapshot is its value at BeginSync: the rows with seq at most that
  // were in the table then, as each later insert or keep takes a later
  // value. Starts each run at the table's largest seq (RecoverDirty), so a
  // row the last run left is never newer than a snapshot of this one.
  uint64_t seq = 0;
  // The seq of the oldest mutation's row (`any`) there may be, or 0 if a sync
  // point or recovery has left none since: with its age (DirtyAges), when
  // they drive a sync point (PeriodicSync::SyncDue; formal/durability.tla's
  // `age`).
  uint64_t any_seq = 0;
  // Likewise of the oldest atime-only row.
  uint64_t atime_seq = 0;
  // The rows' ages, for each of the two waits (NoteDirtyAges, OldEnough). From
  // nothing at each start: a row that the last run left counts from there, so
  // no start syncs at once.
  DirtyAges ages;
  DirtyAges atime_ages;
  // `seq` after the last request that moved it, and when that ended.
  uint64_t moved_seq = 0;
  absl::Time moved_at = absl::InfinitePast();
  // Inodes whose dirty row is known to be durable: committed with
  // sqlite3::Durability::kSync since the table was last cleared. A phase 1
  // touching only these needs no WAL fsync of its own, since startup
  // recovery will treat all of their cached state as unknown anyway (see
  // BeginMutation). With each, what its row says it needs at least: a phase
  // 1 that needs more writes it, with no WAL fsync either (what a row needs
  // says how a running daemon may clear it, and a power loss, which alone
  // could take that write back, leaves nothing for a sync point to do).
  absl::flat_hash_map<int64_t, DirtyNeeds> durable;
  // The files whose fsync has failed and whose row could not be marked, and
  // whether a syncfs has with the same end (RecordFailures).
  absl::btree_set<int64_t> unrecorded_failures;
  bool unrecorded_failed_syncfs = false;
  // The files whose data could not be written, while an open or a later one may
  // have to be told (cache::TellWriteError).
  absl::flat_hash_map<int64_t, WriteError> write_errors;
  // How many changes have asked for a sync point (NoteMutationRow,
  // MarkAtimeRow): what a point sees of the requests served in it.
  uint64_t changes = 0;
  // Whether `any` or `atime` is false over rows that drive no sync point: that
  // wait for a proof, that a point has tried in vain, or that an earlier run
  // left. A change made since drives the next, which tries them all.
  bool some_left_out = false;
  // FillGuards::seq at the phase 1 of the last change that must have started a
  // journal handle on the backing filesystem, and succeeded: the proof that no
  // commit before it had failed (SyncScheme::kOneCommitProvedLater; formal/
  // writeback.tla, Proofs). NoteProof sets it.
  uint64_t proved_at = 0;
};

// The kernel's writeback settings, which dcfs's sync points follow
// (docs/rules/design/dirty-row-no-sooner.md; formal/durability.tla's
// seenPeriod and seenExpiry): read from /proc/sys/vm at startup and again
// whenever one changes (WritebackWatch, in backing.h). The defaults are the
// kernel's (Linux v7.3-rc7), what a Context nothing has initialised has.
struct WritebackSettings {
  // vm.dirty_writeback_centisecs, how often the kernel's flusher writes back
  // what has expired (mm/page-writeback.c:dirty_writeback_interval): the
  // periodic sync point's period. Zero turns the kernel's periodic writeback
  // off (fs/fs-writeback.c:wb_check_old_data_flush), and dcfs's periodic
  // sync point with it (russ, 2026-12-18: "No periodic sync").
  // Read, not pinned: the tests' guests set it (noisy_kernel_test reads the
  // kernel's own), and dcfs reads the machine's.
  static constexpr int64_t kKernelPeriodSeconds = 5;
  static constexpr absl::Duration kKernelPeriod =
      absl::Seconds(kKernelPeriodSeconds);
  absl::Duration period = kKernelPeriod;
  // vm.dirty_expire_centisecs, how old dirty data grows before the flusher
  // writes it back (mm/page-writeback.c:dirty_expire_interval): how old a
  // mutation's dirty row grows before it drives a syncfs.
  // Read, not pinned: as the period above.
  static constexpr int64_t kKernelExpirySeconds = 30;
  static constexpr absl::Duration kKernelExpiry =
      absl::Seconds(kKernelExpirySeconds);
  absl::Duration expiry = kKernelExpiry;
  // vm.dirtytime_expire_seconds, how long the kernel keeps a lazytime
  // access time in memory (fs/fs-writeback.c:dirtytime_expire_interval): how
  // old an atime-only row grows before it drives a syncfs. 0 makes every
  // one due at once, as the kernel's next periodic flush then writes back
  // every lazytime inode (fs/fs-writeback.c:queue_io, Linux v7.3-rc7).
  // Pinned: WritebackFactsTest.ALazyAccessTimeIsWrittenAfterHalfADay
  static constexpr int64_t kKernelAtimeExpiryHours = 12;
  static constexpr absl::Duration kKernelAtimeExpiry =
      absl::Hours(kKernelAtimeExpiryHours);
  absl::Duration atime_expiry = kKernelAtimeExpiry;
  // Whether the source may be mounted with lazytime, the one case in which the
  // kernel waits so long with a time that changed alone (LookForHeldTimes).
  bool holds_times_back = false;
  // How old a row is before dcfs syncs it (docs/rules/design/
  // dirty-row-no-sooner.md): the flusher writes what has expired within one of
  // its periods (formal/writeback_clock.tla).
  absl::Duration Wait() const { return expiry + period; }
  absl::Duration AtimeWait() const {
    return (holds_times_back ? atime_expiry : expiry) + period;
  }
  // How much later still the sync timer comes, so that the kernel has written
  // and the disk, which sleeps no sooner than 60 s after its last I/O, is awake
  // (formal/writeback_clock.tla). For cost alone.
  static constexpr absl::Duration kAfterTheKernel = absl::Seconds(10);
};

// The clock that keeps a cache fill (reading the backing filesystem, then
// recording what it read as present) from overwriting a newer mutation's
// result, or caching data read while a mutation was changing it
// (audit-tristate F1). A mutation's phase 1 begins a change, its end ends it.
//
// Deliberately not in the database: it guards only in-process concurrency
// (a crash makes everything a mutation touched unknown through the dirty
// set anyway), and a fill must be able to check a row it did not know about
// when it started (PopulateDirectory's children).
struct FillGuards : ChangeClock {
  // Of those in flight, the ones with no phase 1 (BeginGuardsOnly), so with no
  // dirty row of their own. For the invariant check alone.
  absl::flat_hash_map<int64_t, int> guards_only;
};

// When the backing filesystem updates an access time on a read (its
// mount's atime option: statvfs's ST_NOATIME and ST_RELATIME). dcfs applies
// it to the reads it serves from the cache itself, a directory's listing and
// a symlink's target (step 23.8; TouchAtime), and records the result
// in the cache only. A regular file's reads go through passthrough and the
// backing filesystem stamps them; dcfs reads that back (DirCacheFS's held
// fills) and predicts nothing.
enum class AtimePolicy {
  kRelative,  // relatime (the default): if older than mtime or ctime, or
              // more than a day old
  kStrict,    // strictatime: on every read
  kNever,     // noatime
};

// mountpoints= (dcfs(8), "Binding a raw directory over its name"): names
// of SOURCE's root that a mount (an administrator's bind) is expected to
// cover, and the nodeids dcfs found at them in this run, each with its name.
// dcfs serves such a name as an empty directory, refuses every
// change at it (EROFS), and never lists, relists or pins what is there. With
// the mount in place no request reaches it, but one may reach what is below, by
// an NFS client's handle or another link of a file. That changes natively, so
// only what is known to be outside is recorded (KnownOutside; the rules are
// formal/names_below.tla's).
struct MountpointNames {
  absl::btree_set<std::string> names;
  // Those of them that are subvolumes: no link crosses one, and dcfs has no
  // row below it, so they need none of the rules.
  absl::btree_set<std::string> subvolumes;
  // `fuse_gen` tells the directory from a later one with its nodeid
  // (cache::StartClean); 0 for a stub.
  struct AtName {
    std::string name;
    uint32_t fuse_gen = 0;
  };
  absl::flat_hash_map<int64_t, AtName> ids;
  // One was taken out on this boot, by this start or one before it.
  bool taken_out = false;
  // Directories found to be below one, or outside, by asking the backing
  // (LookAtSide). Neither changes while dcfs runs: it moves no directory across
  // (EXDEV), and nobody else may move one that is outside. (One that a native
  // program brings out by a race stays in `below`, and is not recorded.) Of the
  // row that has the number now: StartClean takes one out for the next.
  absl::flat_hash_set<int64_t> below;
  absl::flat_hash_set<int64_t> outside;
  // Those for which that failed, whose side is not known: nothing of them is
  // recorded, as of one below, until a later look finds it (LookAtSide). A
  // fact of the directory, not of the request that asked: another's request
  // takes none of it out.
  absl::flat_hash_set<int64_t> unsettled;

  bool Covers(int64_t id) const { return ids.contains(id); }
  bool KnowsSideOrName(int64_t id) const {
    return Covers(id) || outside.contains(id) || below.contains(id);
  }
  // Whether anything may be below a name.
  bool Guarded() const { return names.size() > subvolumes.size(); }
  // Whether the first record that shows an object to be outside needs a dirty
  // mark (rule C): it may be a native change of a moment ago.
  bool MarksFirstRecords() const { return Guarded() || taken_out; }
  // Whether directory `id` is at or below a name, or may be: nothing of it is
  // recorded (CanFill, Mutation::Owns).
  bool Below(int64_t id) const {
    return unsettled.contains(id) ||
           (Guarded() && (Covers(id) || below.contains(id)));
  }
};

// The backing objects DirCacheFS's removed records hold, by inode
// number, for UpsertInode (row F1632): a resolve that finds one
// gives its nodeid its row back instead of a second row and nodeid. Only
// RemovedFiles adds and removes holders, with its records.
// The number alone names the object: a record's O_PATH descriptor pins
// the inode, and a filesystem reuses a number only once its inode is
// freed; FindMatchingRows's generation, handle and birth time tell apart
// objects that held one number at different times. While the record lives,
// no other object gets its number (formal/ident.tla's HeldAt).
class RemovedIdentities {
 public:
  // The nodeid a record answers for, and its FUSE generation.
  struct Holder {
    int64_t id = 0;
    uint32_t fuse_gen = 0;
  };

  void Add(uint64_t ino, Holder holder) {
    holders_.insert_or_assign(ino, holder);
  }
  void Remove(uint64_t ino) { holders_.erase(ino); }
  // The record that holds the object numbered `ino`, if one does:
  // one hash lookup, none of the database.
  std::optional<Holder> Holding(uint64_t ino) const {
    auto it = holders_.find(ino);
    if (it == holders_.end()) return std::nullopt;
    return it->second;
  }
  size_t size() const { return holders_.size(); }

  // ReinstateInode gave `id` its row back with its written hold (from
  // UpsertInode's resolve, a LINK's RecordRelinked, or DESTROY's
  // RecordNamedRemoved), inside a transaction that may still roll back:
  // DirCacheFS::SettleReinstated reads whether the row is there, and lets
  // the record go if it is (a LINK that recorded lets it go itself).
  void NoteReinstated(const AnswerMark &mark, int64_t id) {
    mark.ExpectNames(id);
    reinstated_.push_back(id);
  }
  // The ids noted, for the mark and the round of a settle.
  std::span<const int64_t> ReinstatedIds() const { return reinstated_; }
  // Ends each note of `id`, which by now is in DirCacheFS::written_ or needs
  // no place there. One id at a time: a settle calls the source between two.
  void Settled(const AnswerMark &mark, int64_t id) {
    mark.ExpectNames(id);
    std::erase(reinstated_, id);
  }
  bool AnyReinstated() const { return !reinstated_.empty(); }
  // Keeps the mark of a reinstatement whose transaction is part of a caller's
  // until the settle, which comes after that commit.
  void MarkUntilSettled(AnswerMark mark) { marks_.push_back(std::move(mark)); }
  // Those marks, which end with what this returns.
  std::vector<AnswerMark> TakeMarks() {
    std::vector<AnswerMark> taken;
    taken.swap(marks_);
    return taken;
  }
  // Whether `id` got its row back and no settle has Settled it yet: a
  // relinked object is a written file (ReinstateInode), which may not be in
  // DirCacheFS::written_ until then. A request reinstates a few at most.
  bool Reinstated(int64_t id) const {
    return absl::c_linear_search(reinstated_, id);
  }

 private:
  absl::flat_hash_map<uint64_t, Holder> holders_;
  std::vector<int64_t> reinstated_;
  std::vector<AnswerMark> marks_;
};

// What belongs to one request, and not to the cache. Whoever begins a request
// makes it (fuse_dispatch.cc), and hands it down beside the Context, which
// knows nothing of the request that runs: over a wait that may be another
// (docs/rules/design/coroutine-ready-rules.md, point 1). Work that no request
// asks for, as a start's or a sync point's, has one of its own.
struct Request {
  // The `unique` of the FUSE request, 0 outside one (the join key of the
  // kernel's trace: docs/plan/notes/kernel-tracing-2026-10-31.md, "The join:
  // dcfs's events carry `unique`, nodeid and names").
  uint64_t unique = 0;
  // Whether the request was interrupted (dcfs/interrupts.h):
  // Context::interrupts, but for a part of a request that only a deadly signal
  // may end (AskForLostNames), and never for work outside a request. Never
  // null; not owned.
  Interrupts *absl_nonnull interrupts = &NoInterrupts();
  // How often it reached the backing filesystem, and the first such call: for
  // its `--v=1` line, for the INFO line about the first backing access after an
  // idle period (fuse_dispatch.cc, which begins each request with none), and
  // for DirCacheFS::OwnerMayShowOtherwise.
  // `first_backing_call` is a view of the string literal each BackingCall site
  // passes, so it is safe to keep. `first_backing_at` is the clock then (the
  // idle line's time), read only for a request's first call.
  uint64_t backing_calls = 0;
  std::string_view first_backing_call = {};
  ClockReading first_backing_at = absl::InfinitePast();
  // Whether it asks for a name that the kernel has, and asks for again only
  // because dcfs has it do so (SpinupMonitor::Answered).
  bool kernel_has_name = false;
  // The placeholder a LOOKUP of its name is making anew (DirCacheFS::Lookup),
  // and the instance made for it, which replaces the held one once the reply
  // has reached the kernel.
  std::optional<InodeId> remaking_placeholder = std::nullopt;
  std::optional<ReplyAttr> remade_placeholder = std::nullopt;
};

// Everything a dcfs operation may touch, passed explicitly as the first
// argument of every cache/backing-layer call instead of living in globals.
// Keeping it explicit means there is exactly one place per thread (later:
// per coroutine runner) that owns this state, and tests can build one
// around an in-memory database without any setup beyond constructing it.
//
// Non-owning: the Connection, MountFds and random generator must outlive
// the Context.
struct Context {
  sqlite3::Connection &db;
  // Who changes the database takes its write lock. Not all do yet: the others
  // use `db`, which goes once they do.
  Cache cache{db};
  MountFds &mounts;
  // The source of every new row's FUSE generation (UpsertInode): a
  // uniformly random 32-bit value, never 0 (the root's). Owned by whoever
  // builds the Context (main() owns an absl::BitGen; tests may pass a
  // seeded one).
  absl::BitGenRef rng;
  // The inode ids (InodeId) that currently have at least one
  // writable open outstanding, owned by FileHolds (which points this at
  // its own set in its constructor); null means none (e.g. in unit tests).
  // While an inode is in here the kernel may be writing to it behind the
  // cache's back (FUSE passthrough), so the backing layer keeps its cached
  // attributes marked unknown whenever it records fresh ones (see
  // RefreshAttrsFromFd and docs/design.md, "Attributes while a file is
  // open for writing").
  const absl::flat_hash_set<int64_t> *absl_nullable open_for_write = nullptr;
  // The inodes that had a writable open during this run and whose last
  // FORGET has not come (DirCacheFS::written_), owned by DirCacheFS
  // likewise; null means none. The kernel may store to such a file with no
  // request after its last release, through a mapping that outlived the open
  // (design.md, "mmap after close"), until it forgets the inode. So the
  // backing layer keeps its attributes unknown as it does open_for_write's
  // (MayStoreUnseen in backing.cc), until DirCacheFS::ReconcileWritten. It
  // adds and takes no entry; it notes what a mutation's phase 3 read of one
  // (RecordPhase3Attrs).
  WrittenFiles *absl_nullable written = nullptr;
  // The inode ids that currently have an open backing file (a passthrough
  // open, read-only or not: OpenFiles::FileOf), owned by FileHolds
  // likewise; null means none. The kernel may read such a file at any
  // moment, and the backing filesystem then changes its access time in
  // memory and writes it back lazily, so its attributes are unknown on
  // read (russ, 2026-12-19, row F1630): every record of them keeps them
  // unknown (WriteAttrs, UpdateAttr, UpsertInode), until the last release
  // takes the inode out of here and records them (FillReleasedAttrs).
  const absl::flat_hash_set<int64_t> *absl_nullable open_files = nullptr;
  // The held inode ids whose held_inodes row could not be written when the
  // last writer left (FileHolds::Reconcile), at DESTROY for a writer
  // left (DirCacheFS::KeepHolds), or at an open for reading (FileHolds::
  // HoldForReading), owned by FileHolds likewise; null means none. Their dirty
  // rows outlive a sync point (SyncBacking keeps them, as open_for_write's), so
  // that a writer's hold is never without either, until a later reconcile
  // writes the row. One only read may have neither, and a row that says its
  // attributes are known: the next start goes by `mark`, and this run reads
  // them as unknown (GetAttr, GetAttrAndHandle, ListDir).
  const absl::flat_hash_set<int64_t> *absl_nullable unmarked_holds = nullptr;
  // The objects DirCacheFS's removed records hold (RemovedIdentities),
  // owned by DirCacheFS likewise; null means none. UpsertInode notes in it
  // the nodeids it gives a row back to.
  RemovedIdentities *absl_nullable removed = nullptr;
  // The nodeids the kernel holds, with its count of each (DirCacheFS::
  // lookups_), owned by DirCacheFS likewise; null means none.
  const absl::flat_hash_map<int64_t, uint64_t> *absl_nullable lookup_counts =
      nullptr;
  // The generation that the kernel has of a nodeid it holds whose row went, on
  // a source whose inode numbers make the nodeids: the row that is there next
  // may be another object's, which a request on the nodeid does not mean
  // (DirCacheFS::MeansAnotherObject). It goes when the kernel is told of the
  // nodeid again, with the generation it then has, or forgets it. No entry for
  // an object that a removed record holds, whose number is not used again.
  absl::flat_hash_map<int64_t, uint32_t> held_generations = {};
  // Owned here (unlike the members above): per-connection state that must
  // stay in step with ctx.db's dirty table.
  DirtyState dirty = {};
  // The inodes kept for a dead connection (row F1630, option 1;
  // formal/dcfs_steps.tla's `dheld`): open when an earlier run ended while
  // a FUSE connection of the cache lives, so a program may read or write
  // each through the dead mount at any moment (passthrough needs no
  // daemon). StartRun fills it (DeadOpenRow); DirCacheFS::
  // CheckDeadConnections empties it once every such connection has gone.
  // While here, an inode's attributes and xattrs are never recorded
  // (MayStoreUnseen, CanFillXattrs), no sync point clears its row
  // (SyncBacking) and no release ends its held_inodes row
  // (FillReleasedAttrs, FileHolds::Reconcile).
  absl::flat_hash_set<int64_t> dead_held = {};
  // The mark beside the cache database (dcfs/cache_mark.h), without which an
  // open that cannot be recorded fails. Not owned; null means none (a unit
  // test's).
  CacheMark *absl_nullable mark = nullptr;
  // Whether a program may read any regular file through the dead mount of an
  // earlier run that did not record which it had open (StartRun: no mark).
  // While so, no regular file's attributes are recorded as known
  // (MayStoreUnseen), nor kept by the kernel (DirCacheFS::AttrTimeoutFor).
  // DirCacheFS::CheckDeadConnections ends it (EndUnseenReads).
  bool files_unseen = false;
  void ClearFilesUnseen(const AllAnswerMark &) { files_unseen = false; }
  // Whether a recovering start is reading what it forgot (Startup): no request
  // waits for what a look-up finds, so one that cannot be recorded has failed
  // (ResolveName).
  bool rereading = false;
  FillGuards fills = {};
  // Whether an answer built from the cache may be sent: its files' marks and
  // moves (AnswerMark). Apart from `fills`: a change of the sets that moved
  // those would refuse its own record.
  // Small: an answer is built within one request, and a prune only has the
  // answers being built then built again.
  static constexpr size_t kMaxTouchedAnswers = 1024;
  ChangeClock answers = {.max_touched = kMaxTouchedAnswers};
  // The directories of whose names requests have read a part
  // (PopulateDirectory). MarkUnknown tells it of each name that changes.
  InterruptedReadings interrupted_readings = InterruptedReadings();
  // What the sync points follow (PeriodicSync::RunDueSyncPoint, SyncDue).
  WritebackSettings writeback = {};
  // The source filesystem's atime policy, from its mount options
  // (InitRoot).
  AtimePolicy atime = AtimePolicy::kRelative;
  // Whether the source's mount has nodiratime, which the clone keeps, and
  // whether the source is in a read-only btrfs subvolume, which can change
  // beside dcfs alone: dcfs forwards no ioctl that does it (InitRoot).
  bool source_nodiratime = false;
  bool source_subvolume_read_only = false;
  // The last row whose access time was not due by the rule of relatime, how
  // many rows the cache had changed until then (so that any change ends this),
  // and the seconds of that time: a listing's later parts, and the reply to a
  // READLINK (CachedReadlink), read no row for it until it is a day old
  // (TouchAtime).
  struct AtimeNotDue {
    int64_t id = 0;
    int64_t changes = 0;
    int64_t atime = 0;
  } atime_not_due = {};
  // Of the directories the kernel holds, those known to have the flag that
  // keeps their access time (chattr +A), learnt where dcfs has one open anyway,
  // a listing of the source or a change of its flags (LearnAtimeFlag). The last
  // FORGET takes one out, so this grows with the kernel's inode cache at most.
  // One listed from the cache alone since is not known (F3164).
  absl::flat_hash_set<int64_t> keeps_atime = {};
  // On an idmapped source, of the directories and symlinks that the kernel
  // holds and whose owner or group a stat shows as one that has no mapping:
  // whether the source stamps them all the same, being mapped to that id, as it
  // showed when it was last asked (LetSourceStamp), so that the disk is read
  // for it once. A mount keeps its maps; a SETATTR, which may change the owner,
  // a change of the flags and the last FORGET each take one out.
  absl::flat_hash_map<int64_t, bool> owner_is_mapped = {};
  // By which ids the rows show owners and groups that an idmapped source does
  // not map: as main.cc read the settings before the start, and as each request
  // finds them (DirCacheFS::FollowOverflowIds). Of no use on another source.
  OverflowIds overflow_ids = {};
  // Whether the source filesystem was read-only when this run started
  // (Startup), and neither a sync point nor a change through dcfs has found it
  // writable since (MutationReturned, OpenInode). A program's sync
  // of such a one is answered as the source answers it, OK; no row is cleared
  // (F3121). A sync that finds any other source read-only fails (SyncBacking).
  bool source_read_only_at_start = false;
  // The daemon's /proc, in whose mount table a start finds the filesystem of an
  // idmapped source (NoWriteFailedBefore). main.cc's, and none in some tests.
  const ProcDir *absl_nullable proc = nullptr;
  // What dcfs does differently for the source's file system, made once by
  // InitRoot (BackingFilesystemFor its f_type and the kernel's release). The
  // default is the generic way, which a Context nothing has initialised has.
  BackingFilesystem filesystem = {};
  // The derived xattrs (BackingFilesystem::derived_xattrs) that listxattr lists
  // for each object, read of the root at the start (InitRoot).
  std::vector<std::string> derived_xattr_names = {};
  // The xattrs that the source's mount has no support for at all, as a name or
  // as a prefix that ends in a dot (InitRoot, UnsupportedXattrs): a getxattr of
  // one is EOPNOTSUPP, not ENODATA. The names of the ACLs, where it has none.
  std::vector<std::string> unsupported_xattrs = {};
  std::atomic<bool> said_root_is_refused = false;  // NoteIfRootIsRefused
  // The unique id of SOURCE's own mount (StartRun), which statmount(2) can ask
  // for its superblock's flags; the clone dcfs serves from is in no namespace.
  uint64_t source_mount_id = 0;
  // Whether the source filesystem is known to fail syncfs once stopped on the
  // running kernel (`filesystem.syncfs_fails_when_stopped`, copied by
  // InitRoot): ext4 from Linux 6.13, xfs from 5.17. If not, a sync point
  // fsyncs the source's root after its syncfs, which a stopped filesystem fails
  // (SyncBacking). The default is what a Context nothing has
  // initialised has: the fsync stays.
  bool syncfs_fails_if_stopped = false;
  // The longest name, in bytes, the source filesystem accepts: its
  // statfs(2) f_namelen, read by InitRoot. A longer name is never answered
  // from the cache (LookupOrPopulate). The default is what a
  // Context nothing has initialised has.
  size_t name_max = NAME_MAX;
  // The removed files that dcfs keeps by hidden names, where `filesystem`
  // renames a held file that is removed; elsewhere none.
  std::optional<HiddenFiles> hidden_files = std::nullopt;
  // the `mountpoints=` names, and the nodeids found at them.
  MountpointNames mountpoints = {};
  // Whether the cache has, or had, the row of a file that a handle reached and
  // no name has led to yet (RecordByNumber; cache_state.unnamed_rows), where
  // SOURCE is a directory inside its filesystem. Such a file may be outside
  // SOURCE, where it changes with no request, so as below a mountpoint name
  // nothing is recorded of it until the cache has a name for it (KnownOutside).
  bool unnamed_rows = false;
  void NoteUnnamedRows(const AllAnswerMark &) { unnamed_rows = true; }

  // Only a derived nodeid can replace a row under the same number.
  std::optional<int64_t> MountpointIdToClean(uint64_t ino) const {
    if (!filesystem.handle_format.has_value() || mountpoints.names.empty()) {
      return std::nullopt;
    }
    auto id = static_cast<int64_t>(kDerivedNodeidBase + ino);
    if (!mountpoints.KnowsSideOrName(id)) return std::nullopt;
    return id;
  }
  AnswerMark MarkMountpointRow(uint64_t ino) {
    std::optional<int64_t> id = MountpointIdToClean(ino);
    return {answers,
            id.has_value() ? std::span(&*id, 1) : std::span<int64_t>()};
  }

  // Whether there may be rows with that nothing recorded (KnownOutside).
  bool MayLackSide() const { return mountpoints.Guarded() || unnamed_rows; }
  // The protocol events (dcfs/protocol_events.h): records nothing in
  // production; trace validation's recorder in the testonly builds. Never
  // null; not owned.
  ProtocolEvents *absl_nonnull events = &NoProtocolEvents();
  // Where a request learns that it was interrupted (Request::interrupts):
  // SessionLoop in the daemon, never in unit tests unless they set one. Never
  // null; not owned.
  Interrupts *absl_nonnull interrupts = &NoInterrupts();
  // The kernel's FUSE caches, for the attributes it keeps after a file
  // attribute set (dcfs/kernel_cache.h): SessionLoop in the daemon, never
  // in unit tests unless they set one. Never null; not owned.
  KernelCache *absl_nonnull kernel_cache = &NoKernelCache();
  // The time, for every decision by it (the periodic sync point, relatime at a
  // listing or readlink): in tests an absl::SimulatedClock's. Production code
  // reads it nowhere else (tools/banned_symbols.txt).
  absl::AnyInvocable<ClockReading() const> now = FileClockNow;
  // For a time after a change that `now` is before (TouchAtime), alone.
  absl::AnyInvocable<ClockReading() const> fine_now = FineClockNow;
  // When MayWarnUncached (backing.h) last allowed a warning, as WarningTicks
  // says it, since an absl::Time is too long for an atomic; none yet at first.
  std::atomic<int64_t> last_uncached_warning = kNoWarningYet;
  // The same of MayWarnUnread.
  std::atomic<int64_t> last_unread_warning = kNoWarningYet;
  static constexpr int64_t kNoWarningYet = std::numeric_limits<int64_t>::min();
  // chosen: a power of two that is more than the microseconds of a second.
  static constexpr int64_t kWarningTicksPerSecond = 1 << 20;
  // How often the backing filesystem was reached so far, in a request or not
  // (each ProtocolEvents::BackingCall site).
  std::atomic<uint64_t> backing_calls = 0;
  void NoteBackingCall(Request &of, std::string_view what)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    backing_calls.fetch_add(1, std::memory_order_relaxed);
    ++of.backing_calls;
    if (of.first_backing_call.empty()) {
      of.first_backing_call = what;
      of.first_backing_at = now();
    }
  }
};

// Installs `events` (never null; not owned) as `ctx`'s observer: its
// Context::events, and the observer of its database's statements and
// transactions (sqlite3::Connection::set_observer, the cost counters).
inline void Observe(Context &ctx, ProtocolEvents *absl_nonnull events) {
  ctx.events = events;
  ctx.db.set_observer(events);
}

// Whether reading a file of the source moves no access time, whoever reads it
// through dcfs: the source's mount has noatime, and with it dcfs's own clone of
// it, through which every read goes. (Not on NFS, whose server decides.)
inline bool ReadsMoveNoAtime(const Context &ctx) {
  return ctx.atime == AtimePolicy::kNever &&
         ctx.filesystem.mount_flags_rule_atime;
}

}  // namespace dcfs

#endif  // DCFS_CONTEXT_H_
