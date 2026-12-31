// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_INVARIANT_CHECKER_H_
#define DCFS_TESTONLY_INVARIANT_CHECKER_H_

// The invariant checks of the testonly observer (dcfs/protocol_events.h;
// docs/design.md, "Runtime invariant checks"; step 26.2). Test-only: the
// daemon of the testonly checking build (//dcfs:main_static_checked, which
// the fast and presubmit tiers' guests run) and the forged-request harness
// install it; production binaries link the no-op.
//
// What it checks, and where (each check's name is what a violation
// reports):
//
//  At every phase 1 of a mutation (MutationBegun):
//   no-phase-1-refusal  an unlink's, rmdir's or rename's phase 1 finds the
//       entries of each directory it changes as they were when the request
//       began: no mutation that changes that directory's entries began or
//       ended since, and none is in flight. The kernel holds those
//       directories' locks from before it sends the request until dcfs
//       replies (Linux v7.3-rc7 fs/namei.c: filename_unlinkat :5729 and
//       filename_rmdir :5594 through start_dirop's inode_lock_nested
//       :2947; a rename's __start_renaming :6330 through lock_rename
//       :3811), and every change of a directory's entries takes its lock
//       (a create's filename_create :5121), so what the request's resolve
//       found is what the names hold at its phase 1, and phase 1 verifies
//       nothing (BeginRemove). What takes none of those locks may
//       come in between: an open, a release, a write, a setattr of the
//       child, or a rename of a parent directory in its own parent
//       (vfs_rename locks a moved directory only between two parents,
//       :6185). A change of a directory's entries is the phase 1 of a
//       create, mknod, mkdir, symlink, link, unlink, rmdir or rename that
//       names it as a parent, until its end; a mutation begun outside any
//       request (a test's own) is one of every inode it names.
//
//  At every backing syscall (BackingCall):
//   no-transaction-at-backing-call  no transaction is open on the cache
//       database and no statement is part way through its rows (a read
//       cursor holds a read transaction): docs/design.md, "Rules that hold
//       now so that coroutines need no redesign".
//   dirty-set  every inode with a mutation in flight (FillGuards::inflight,
//       between its phase 1 and its end) has its dirty row: phase 1 commits
//       it before the syscall, and a sync point keeps it while the mutation
//       is in flight. A Mutation with no phase 1 (BeginGuardsOnly) has none.
//
//  At a listing's or a resolve's insert of a row (ChildRowRecorded, inside
//  its transaction, which the queries see):
//   dirty-set  (step 23.11, RecordChild's fill rule) a row a fill
//       inserts under a directory with a mutation's mark has a mutation's
//       mark of its own: born dirty.
//
//  At the end of every request, after its reply (RequestEnd), for the rows
//  the request changed (SQLite's update hook tells which, so the work is
//  proportional to them, not to the database) and the inodes it named. A
//  DELETE with no WHERE (ClearDirty's one-statement clear, RecoverDirty)
//  would be a truncation, which calls no update hook; the checker gives
//  the dirty table a TEMP trigger (this connection's only, never in the
//  database file), which makes SQLite delete row by row, so that the hook
//  names every dirty row that goes (SeeEveryDirtyDelete):
//   no-transaction-at-request-end  as above, once the request is over.
//   tri-state  an inode's attributes recorded as current have every column
//       and a link count above 0 (WriteAttrs keeps nlink 0
//       unknown); a refused dentry has its subvolume row, and a subvolume
//       row's dentry is refused or unknown (the row outlives its refusal
//       while the name is unknown; recording it present or absent deletes
//       the row).
//   identity  only the root has FUSE generation 0.
//   dirty-set  as above; an inode in Context::dirty.durable has its dirty
//       row (phase 1's fast path skips the insert for those); if
//       Context::dirty.any is false the table has no mutation's row, and
//       if .atime is false no atime-only row (two counts the update hook
//       keeps in step, read whole at the first request's end and at each
//       full check: a request does not read the table); a dirty row that
//       went (only a sync point or recovery deletes one) was not of an
//       inode with a mutation in flight, open for writing, or durable; and
//       a mutation's row of a file the kernel may store to with no request
//       says so (dirty.needs, row F3025).
//   answer-marks  no file is marked in Context::answers (AnswerMark), at the
//       end of a request that is not inside another.
//   writable-open  an inode open for writing (Context::open_for_write) has
//       its attributes unknown and its dirty row (BeginWriting's phase 1;
//       a sync point keeps it), and is in DirCacheFS::written_ (its last
//       FORGET reconciles it) unless it is a removed object; a BackingFile
//       with writable opens is open for writing; refs >= writable_refs.
//   open-count  every inode's BackingFile counts exactly the open files the
//       kernel holds of it (DirCacheFS::open_files_: OPEN, CREATE and
//       TMPFILE replies not yet released) in refs, and the writable ones in
//       writable_refs, or up to one more for each OPEN, CREATE or
//       TMPFILE in flight around the request ending (it counts before its
//       waits and adds its open file at its reply); an open file has one
//       (row F3013). Checked at every request's end, over every inode.
//   held-unknown  an inode dcfs holds open (Context::open_files) has its
//       attributes unknown (formal/dcfs.tla, HeldUnknown: unknown on read).
//       This and held-row except a file whose open for reading could not be
//       recorded, while the cache's mark is durably gone
//       (FileHolds::HoldForReading).
//   held-row  a held_inodes row exists only for an inode this run's opens
//       hold, or in written_, or a removed record a reinstatement gave its
//       row back before its settle (after DESTROY, rows are the next
//       start's), and every inode
//       held, not open for writing, that has an inodes row has its
//       held_inodes row; one open for writing may have one or not (its
//       mutation's row stands for it until the last writer leaves).
//       Checked at every full check, and at a request's end when it changed
//       a held_inodes row or the holds: one read of the small table. Its
//       dheld clause: an inode kept for a dead connection
//       (Context::dead_held) that has a row has its held_inodes row and a
//       mutation's dirty row (formal/dcfs_steps.tla, DeadOpenRow), checked
//       also when a dirty row changed while any is kept.
//   written-kind  a held_inodes row is a written hold (written = 1) exactly
//       when its inode is in this run's written-file set (Context::written)
//       and has an inodes row (formal/dcfs.tla, WrittenKindExact), save the
//       code's one conservative excess: a written hold of an inode still a
//       removed record (a resolve's reinstatement wrote it, and its settle,
//       which adds the inode to written_, has not run or could not read the
//       row: DirCacheFS::SettleReinstated). Checked with held-row, and when
//       written_ changed; not after DESTROY (the model's "up" only), nor
//       for an entry older than the run (a harness's StartRun under a live
//       DirCacheFS, as for stale opens) until it leaves written_.
//   dead-conn-unknown  an inode kept for a dead connection has its
//       attributes unknown (formal/dcfs.tla, DeadConnUnknown), and so has
//       every regular file while Context::files_unseen.
//   known-copy-only-when-held  a copy of an inode's attributes exists only
//       in a row with its held mark (its held_inodes row, the schema's only
//       place for one: formal/dcfs.tla, KnownCopyOnlyWhenHeld), that row
//       only for an inode with a row (the foreign key's cascade; this finds
//       it turned off), and never while the inode is open for writing (a
//       writable open forgets the copy: formal/dcfs_atime.tla, FOpenW).
//   lookup-count  DirCacheFS::lookups_ holds only positive counts, and a
//       FORGET never drops more lookups than were counted (checked when it
//       arrives: Forgetting).
//   held-fds  at most max_held_fds_ entries of DirCacheFS::written_ hold a
//       descriptor. That the count is the number of entries that hold one
//       is a property of WrittenFiles (dcfs/written_files.h), proved by its
//       own tests; the whole check counts them again, and DESTROY's
//       (CheckDestroying, before Destroy empties them) does.
//   removed-record  a removed record (DirCacheFS::removed_) exists only
//       while the kernel holds a lookup of its nodeid, and never beside a
//       written_ entry (RetireRemoved takes it).
//  The DirCacheFS-wide counts are recounted while removed_ and the open
//  files hold at most kRecountLimit entries; above that only the
//  request's own inodes are checked (DESTROY's check still recounts).
//  The limit keeps a request's check from growing with the files written
//  in the run (readdir_boundary_test's 6000 created files made its warm
//  listing quadratic at 16384).
//
//  At Startup's end, after its probe of the recovered rows
//  (RunStarted), and after DESTROY (Destroyed): all of the above over the
//  whole database and every DirCacheFS entry. StartRun's end
//  (RunStarting) checks nothing: the rows it recovered are probed after
//  it, and its opens (the harness's, standing for a crash) are the crashed
//  run's.
//
// A violation is fatal: LOG(FATAL) "invariant violated: FAILED_PRECONDITION:
// <invariant>: <what> (in request <OPCODE> nodeid <n>...)" (or "in Startup",
// "in DESTROY", "outside any request"), after the same line, as
// "DCFS-INVARIANT-VIOLATION FAILED_PRECONDITION: <invariant>: ...", is written
// to `console_fd` if there is one (the daemon's is /dev/console, the guest's
// serial log, where @bedrock//test/qemu:run_qemu fails the run on it: a daemon
// writes its log to a file the guest script may never read). A check that
// could not run is one too ("invariant-checker: a check could not run:
// <status> ..."), except one whose query failed because the cache database's
// storage failed (sqlite3::IsStorageFailure: the cache disk's EIO, which the
// daemon's requests get too), which is logged at WARNING.
//
// Not thread-safe: dcfs serves one request at a time.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "sqlite3.h"

namespace dcfs {

// The FUSE opcode name of `op` ("LOOKUP", "BATCH_FORGET", ...).
std::string_view OpName(Op op);

// The lookups the kernel holds of `id`, by dcfs's count. No entry means none:
// DropLookups erases a count that reaches 0 and a nodeid dcfs never replied
// with has none, so Bookkeeping::Lookups' nullopt is a fact about the kernel,
// not a missing reading.
uint64_t LookupsHeld(const Bookkeeping &fs, Ino id);

class InvariantChecker final : public ProtocolEvents {
 public:
  // See the top of this file for the DirCacheFS-wide recounts.
  static constexpr size_t kRecountLimit = 1024;

  // `console_fd` (not owned; none for no console): where a violation is also
  // written (see the top of this file). The harness passes none: its death
  // tests' violations must not reach the serial log.
  explicit InvariantChecker(
      absl::optional_ref<const FileDescriptor> console_fd = std::nullopt);
  InvariantChecker(const InvariantChecker &) = delete;
  InvariantChecker &operator=(const InvariantChecker &) = delete;
  InvariantChecker(InvariantChecker &&) = delete;
  InvariantChecker &operator=(InvariantChecker &&) = delete;
  // Removes the update hook from the database it was attached to, which
  // must still be open.
  ~InvariantChecker() override;

  // The ProtocolEvents check hooks: each aborts on a violation.
  void BackingCall(Context &ctx, std::string_view what,
                   absl::SourceLocation site) override;
  void CheckRequestBegin(Context &ctx, const Bookkeeping &fs,
                         const ProtocolRequest &request) override;
  void CheckRequestEnd(Context &ctx, const Bookkeeping &fs,
                       const ProtocolRequest &request) override;
  void CheckForgetting(Context &ctx, const Bookkeeping &fs, uint64_t ino,
                       uint64_t nlookup) override;
  void CheckRunStarting(Context &ctx) override;
  void CheckRunStarted(Context &ctx) override;
  void CheckDestroying(Context &ctx, const Bookkeeping &fs) override;
  void CheckDestroyed(Context &ctx, const Bookkeeping &fs) override;
  void ChildRowRecorded(Context &ctx, Ino dir, Ino child, bool filled,
                        bool created) override;
  // The no-phase-1-refusal check and the entries clocks it reads.
  void MutationBegun(Context &ctx, IdsFn ids, bool synced) override;
  void MutationEnded(Context &ctx, IdsFn ids) override;

  // Every statement the checker runs starts with this comment, so that the
  // cost counter (testonly/cost_counter.h) leaves the checker's own steps
  // out.
  static constexpr std::string_view kSqlMarker = "/*invariant-checker*/";

  // The checks themselves, for a test that wants to look rather than die
  // (step 26.6 checks the invariants after each injected fault): OK, or
  // the first violation, a FailedPrecondition whose message starts with
  // the invariant's name. Another error is a query of the checker's own
  // that failed. `fs` may be null: no DirCacheFS checks then.
  //
  // What BackingCall checks.
  absl::Status CheckBackingCall(Context &ctx);
  // What RequestEnd checks: the rows changed since the last check, and the
  // inodes `ids`; forgets those rows.
  absl::Status CheckChanged(Context &ctx, const Bookkeeping *fs,
                            std::span<const InodeId> ids);
  // What RunStarted and Destroyed check: everything; forgets the changed
  // rows.
  absl::Status CheckAll(Context &ctx, const Bookkeeping *fs);

  // For the step 26.6 fault sweep (dcfs/dir_cache_fs_sweep_test.cc,
  // FaultSitesTest). `observer` is called with each backing call's site,
  // after its checks (empty: none). With `record` the hooks record a
  // violation (violations()) instead of aborting, so that one iteration's
  // finding does not end the sweep.
  void ObserveBackingCalls(
      absl::AnyInvocable<void(absl::SourceLocation)> observer) {
    on_backing_call_ = std::move(observer);
  }
  void RecordViolations(bool record) { recording_ = record; }
  // For the tests of the checks themselves: the hooks check a copy of the
  // bookkeeping that `edit` has changed (a FakeBookkeeping), not the real
  // one; empty: the real one. The edit runs at every hook, so it is
  // idempotent.
  void TamperBookkeeping(absl::AnyInvocable<void(FakeBookkeeping &)> edit) {
    tamper_ = std::move(edit);
  }
  const std::vector<std::string> &violations() const { return violations_; }

 private:
  // One request being served (requests nest; see RequestBegin), or
  // Startup's or DESTROY's check (`label`).
  struct Frame {
    std::string_view label = {};
    Op op = Op::kOther;
    uint64_t nodeid = 0;
    // The inodes it named (its nodeid, a rename's or link's new parent,
    // what a FORGET forgot), checked at its end with the rows it changed.
    std::vector<InodeId> ids = {};
    // What it forgot of each nodeid so far (Forgetting).
    absl::flat_hash_map<InodeId, uint64_t> forgotten = {};
    // The directories whose entries its first mutation changes, until that
    // begins (see EntriesDirs).
    std::vector<InodeId> parents = {};
    // An unlink's, rmdir's or rename's: each parent's entries clock when it
    // began, until its phase 1 (no-phase-1-refusal).
    std::vector<std::pair<InodeId, uint64_t>> resolved = {};
  };
  // The changes of one directory's entries (no-phase-1-refusal).
  struct Entries {
    uint64_t clock = 0;  // the number of them that began or ended
    int in_flight = 0;
  };
  // A mutation in flight: its inodes, sorted, and the directories whose
  // entries it changes.
  struct InFlight {
    std::vector<InodeId> ids;
    std::vector<InodeId> dirs;
  };

  // The directories of `ids` (sorted) whose entries a mutation of them
  // changes, by the request it begins in (see the top of this file): a
  // request's first mutation is its phase 1.
  std::vector<InodeId> EntriesDirs(std::span<const InodeId> ids) const;
  // no-phase-1-refusal, at the innermost request's first phase 1.
  absl::Status CheckPhase1(const Frame &frame) const;

  // The per-inode checks of `id`: its row's columns if `row_changed`, and
  // what being open for writing or durably dirty requires.
  absl::Status CheckInode(Context &ctx, const Bookkeeping *fs, InodeId id,
                          bool row_changed);
  // The checks of an inodes row's own columns: `row` is (id, attrs_valid,
  // fuse_gen, nlink, whether an attribute column is NULL, whether only a part
  // of the birth time is there, whether it is a regular file).
  absl::Status CheckInodeRow(const Context &ctx, const Bookkeeping *fs,
                             sqlite3::Statement &row);
  // Of a row whose attributes are known: no dead connection may read or write
  // its object.
  static absl::Status CheckDeadMounts(const Context &ctx, InodeId id,
                                      bool is_file);
  // The dentry with rowid `rowid`, if it still exists: refused only with
  // a stub, present or absent only without one. Adds its parent and child
  // to `interest`.
  absl::Status CheckDentry(Context &ctx, int64_t rowid,
                           absl::flat_hash_set<InodeId> &interest);
  // CheckAll; `destroyed`: after DirCacheFS::Destroy, which empties
  // written_ by design (an inode still open for writing then is not in
  // it).
  absl::Status CheckEverything(Context &ctx, const Bookkeeping *fs,
                               bool destroyed);
  // DirCacheFS's bookkeeping: for the inodes in `interest` (and the
  // recounts below kRecountLimit), or everything if it is null.
  absl::Status CheckBookkeeping(const Context &ctx, const Bookkeeping &fs,
                                const absl::flat_hash_set<InodeId> *interest,
                                bool destroyed);
  // removed-record, for the removed record of `id`.
  absl::Status CheckRemoved(const Bookkeeping &fs, InodeId id);
  // open-count, over every open file and shared backing file.
  absl::Status CheckOpenCount(const Bookkeeping &fs);

  // Whether `id` is open for writing (Context::open_for_write), as the
  // checks see it: not if the open is older than the run (see
  // RunStarted).
  bool OpenForWrite(const Context &ctx, InodeId id) const;
  // Whether dcfs holds `id` open (Context::open_files), as the checks see
  // it: not if the open is older than the run.
  bool Held(const Context &ctx, InodeId id) const;
  // known-copy-only-when-held, for `id`'s held_inodes row, if it has one.
  absl::Status CheckHeldRow(Context &ctx, InodeId id) const;
  // The ids held by this run's opens (Held), in order.
  std::vector<InodeId> Holds(const Context &ctx) const;
  // Whether Holds, which of them are open for writing, which have no open
  // left in `fs` (none known with no `fs`), the files kept for a dead
  // connection, or the written-file set changed since last checked;
  // updates the last_ fields.
  // With `changed`, adds the inodes that came or went in each of them.
  bool HoldsChanged(const Context &ctx, const Bookkeeping *fs,
                    absl::btree_set<InodeId> *changed = nullptr);
  // held-row, given every held_inodes row's inode (`rows`, in order); after
  // DESTROY (`destroyed`), rows without a hold are the next start's. Then
  // written-kind, unless `destroyed`.
  absl::Status CheckHolds(Context &ctx, const Bookkeeping *fs,
                          std::span<const InodeId> rows, bool destroyed);
  // held-row and written-kind for `ids` (in order) alone, from held_rows_
  // and the last_ sets, as CheckHolds and CheckWrittenKind check them
  // all. An inode that passes only by an allowance (a removed record's
  // reinstated written hold) is kept in allowed_ to be looked at again.
  absl::Status CheckHoldsOf(Context &ctx, const Bookkeeping *fs,
                            const absl::btree_set<InodeId> &ids);
  // held-row for `id`, the first pass of CheckHoldsOf.
  absl::Status CheckHeldRowOf(Context &ctx, const Bookkeeping *fs, InodeId id);
  // Which inodes to check at a request's end (CheckHoldsOf), from the
  // rows `held`, `inodes` and `dirty` the hook named.
  absl::Status CheckHoldsChanged(Context &ctx, const Bookkeeping *fs,
                                 const absl::flat_hash_set<int64_t> &held,
                                 const absl::flat_hash_set<int64_t> &inodes,
                                 const absl::flat_hash_set<int64_t> &dirty);
  // Whether held_rows_ is what `rows` (the held_inodes table) says.
  absl::Status HeldRowsAreTheTable(
      std::span<const std::pair<InodeId, bool>> rows) const;
  // written-kind, given written_'s entries (`written`, in order).
  absl::Status CheckWrittenKind(Context &ctx, const Bookkeeping *fs,
                                std::span<const InodeId> written);
  // written-kind for `id`, whose held_inodes row is a written hold
  // (`row_written`) and which is in written_ (`in_set`), or not. `allowed`
  // (if not null) says whether it passed only by the reinstatement's
  // allowance.
  static absl::Status WrittenKindOf(Context &ctx, const Bookkeeping *fs,
                                    InodeId id, bool row_written, bool in_set,
                                    bool *allowed);
  // Drops from stale_opens_ what is no longer open (for writing, or at
  // all: Context::open_files).
  void ForgetReleasedStaleOpens(const Context &ctx);

  // Gives main.dirty a no-op TEMP trigger once it exists: a table with a
  // trigger is never truncated, so the update hook sees every deleted row
  // (ClearDirty's and RecoverDirty's DELETE FROM dirty with no WHERE).
  absl::Status SeeEveryDirtyDelete(Context &ctx);

  // Points the update hook at ctx.db if it is not there yet.
  void Attach(Context &ctx);
  // dirty-set (see dirty_rows_): reads every dirty row; folds in the rows
  // `changed` (or reads every row, if none were read yet); and checks that
  // Context::dirty.any and .atime, when false, have no row of their kind.
  absl::Status ReadDirtyRows(Context &ctx);
  absl::Status SeeDirtyChanges(Context &ctx,
                               const absl::flat_hash_set<int64_t> &changed);
  void NoteDirtyRow(int64_t inode, size_t kind);
  absl::Status CheckDirtyNeeds(const Context &ctx, int64_t inode, size_t kind,
                               int64_t needs);
  // held-row (see held_rows_): folds in the rows `changed` (or reads every
  // row, if none were read yet, and then says so in `read_all`).
  absl::Status SeeHeldChanges(Context &ctx,
                              const absl::flat_hash_set<int64_t> &changed,
                              bool *read_all);
  void ForgetDirtyRow(int64_t inode);
  absl::Status DirtyFlagsHold(const Context &ctx) const;
  static void OnUpdate(void *self, int op, const char *db, const char *table,
                       sqlite3_int64 rowid);
  // "in request LOOKUP nodeid 1, inside ...", "in DESTROY" or "outside
  // any request".
  std::string Where() const;
  // Aborts with `violation`, unless the cache database's storage failed
  // (see the top of this file).
  void Fail(const absl::Status &violation);
  void FailIfNotOk(const absl::Status &status) {
    if (!status.ok()) Fail(status);
  }

  // The bookkeeping a hook checks: `real`, or a copy of it with tamper_
  // applied, kept in `storage`.
  const Bookkeeping &Seen(const Bookkeeping &real,
                          std::optional<FakeBookkeeping> &storage);

  absl::optional_ref<const FileDescriptor> console_fd_;
  absl::AnyInvocable<void(FakeBookkeeping &)> tamper_;
  ::sqlite3 *db_ = nullptr;
  std::vector<Frame> frames_;
  absl::AnyInvocable<void(absl::SourceLocation)> on_backing_call_;
  bool recording_ = false;
  std::vector<std::string> violations_;
  // The TEMP trigger is in place (SeeEveryDirtyDelete).
  bool no_truncate_ = false;
  // The inodes open (for writing or not) when the run started (see
  // CheckRunStarting).
  absl::flat_hash_set<InodeId> stale_opens_;
  // The entries of Context::written when the run started (the harness's
  // stand-in for a crash, as stale_opens_), left out of written-kind until
  // they leave written_.
  absl::flat_hash_set<InodeId> stale_written_;
  // no-phase-1-refusal's state: each directory's entries changes, and the
  // mutations in flight. A run starts with none (CheckRunStarting).
  absl::flat_hash_map<InodeId, Entries> entries_;
  std::vector<InFlight> in_flight_;
  // The rows changed since the last check, by table (rowids; an inode's
  // and a dirty row's rowid is its id).
  absl::flat_hash_set<int64_t> inodes_;
  absl::flat_hash_set<int64_t> dentries_;
  absl::flat_hash_set<int64_t> subvolumes_;
  absl::flat_hash_set<int64_t> dirty_;
  absl::flat_hash_set<int64_t> xattrs_;
  absl::flat_hash_set<int64_t> directories_;
  absl::flat_hash_set<int64_t> symlinks_;
  // held_inodes rows, by rowid (its inode).
  absl::flat_hash_set<int64_t> held_;
  // The holds (Holds), those of them open for writing, and those with no
  // open left, as the last held-row check saw them.
  std::vector<InodeId> last_holds_;
  std::vector<InodeId> last_writing_;
  std::vector<InodeId> last_unopened_;
  // Context::dead_held as HoldsChanged last saw it, sorted.
  std::vector<InodeId> last_dead_held_;
  // Context::written's entries as HoldsChanged last saw them, sorted.
  std::vector<InodeId> last_written_;
  // dirty-set: the dirty table as the checker last saw it, each row's
  // reason by rowid (its inode: 0 a mutation's, 1 an access time's, 2 an
  // unseen store's), and how many rows have each. Read whole once
  // (ReadDirtyRows: at the first request's end and at every full check),
  // then kept in step from dirty_, the rows the update hook saw change, so
  // that a request's end compares the flags with the counts and reads no
  // table. Not known until the first read, and again after the connection
  // changes (Attach).
  absl::flat_hash_map<int64_t, size_t> dirty_rows_;
  // schema.sql's dirty.reason CHECK: 'mutation', 'atime', 'store'; and a
  // failed row (dirty.needs), which no flag speaks of.
  static constexpr size_t kDirtyReasons = 4;
  std::array<int64_t, kDirtyReasons> dirty_counts_ = {};
  bool dirty_rows_known_ = false;
  // held-row, written-kind: the held_inodes table as the checker last saw
  // it, each row's inode with whether it is a written hold. Read whole at
  // the first request's end and at every full check (the check of this
  // copy too), and between them kept in step from held_, the rows the
  // update hook saw change, read again by inode, as dirty_rows_ is. Not
  // known until the first read, and again after the connection changes
  // (Attach).
  absl::btree_map<InodeId, bool> held_rows_;
  bool held_rows_known_ = false;
  // The inodes that last passed held-row or written-kind only by the
  // allowance of a removed record's reinstated written hold, which ends
  // when the record is settled or gone: in none of the sets compared, so
  // they are looked at again at every request's end until it has.
  absl::btree_set<InodeId> allowed_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_INVARIANT_CHECKER_H_
