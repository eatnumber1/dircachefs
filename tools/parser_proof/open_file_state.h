// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A DirCacheFS with one file, in any state that its counts of opens allow: what
// the proofs of an open and of a release begin with (harness_open_file.cc,
// harness_release_file.cc). Its tables are its own, reached by name.

#ifndef TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_
#define TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_holds.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/pending_deletes.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};

struct OpenFilesTag {};
constexpr auto MemberOf(OpenFilesTag);
template struct Expose<OpenFilesTag, &DirCacheFS::open_files_>;

struct BackingFilesTag {};
constexpr auto MemberOf(BackingFilesTag);
template struct Expose<BackingFilesTag, &OpenFiles::files_>;
inline auto &BackingFiles(DirCacheFS &fs) {
  return (fs.*MemberOf(OpenFilesTag())).*MemberOf(BackingFilesTag());
}

// The open files, by handle.
struct OpensTag {};
constexpr auto MemberOf(OpensTag);
template struct Expose<OpensTag, &OpenFiles::opens_>;
inline auto &Opens(DirCacheFS &fs) {
  return (fs.*MemberOf(OpenFilesTag())).*MemberOf(OpensTag());
}

struct HoldsTag {};
constexpr auto MemberOf(HoldsTag);
template struct Expose<HoldsTag, &DirCacheFS::holds_>;

struct OpenFilesHeldTag {};
constexpr auto MemberOf(OpenFilesHeldTag);
template struct Expose<OpenFilesHeldTag, &FileHolds::held_>;
inline auto &OpenFilesHeld(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(OpenFilesHeldTag());
}

struct OpenForWriteTag {};
constexpr auto MemberOf(OpenForWriteTag);
template struct Expose<OpenForWriteTag, &FileHolds::writing_>;
inline auto &OpenForWrite(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(OpenForWriteTag());
}

struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &DirCacheFS::written_>;
inline auto &Written(DirCacheFS &fs) { return fs.*MemberOf(WrittenTag()); }

// How many written files hold a descriptor.
struct HeldCountTag {};
constexpr auto MemberOf(HeldCountTag);
template struct Expose<HeldCountTag, &WrittenFiles::held_>;
inline size_t &HeldCount(DirCacheFS &fs) {
  return Written(fs).*MemberOf(HeldCountTag());
}

struct RemovedObjectsTag {};
constexpr auto MemberOf(RemovedObjectsTag);
template struct Expose<RemovedObjectsTag, &DirCacheFS::removed_>;
inline auto &RemovedObjects(DirCacheFS &fs) {
  return fs.*MemberOf(RemovedObjectsTag());
}

struct UnmarkedHoldsTag {};
constexpr auto MemberOf(UnmarkedHoldsTag);
template struct Expose<UnmarkedHoldsTag, &FileHolds::unmarked_>;
inline auto &UnmarkedHolds(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(UnmarkedHoldsTag());
}

struct DeletesTag {};
constexpr auto MemberOf(DeletesTag);
template struct Expose<DeletesTag, &DirCacheFS::deletes_>;

struct RefusedDeletesTag {};
constexpr auto MemberOf(RefusedDeletesTag);
template struct Expose<RefusedDeletesTag, &PendingDeletes::refused_>;
inline auto &RefusedDeletes(DirCacheFS &fs) {
  return (fs.*MemberOf(DeletesTag())).*MemberOf(RefusedDeletesTag());
}

struct UnreadRemovalsTag {};
constexpr auto MemberOf(UnreadRemovalsTag);
template struct Expose<UnreadRemovalsTag, &PendingDeletes::unread_>;
inline auto &UnreadRemovals(DirCacheFS &fs) {
  return (fs.*MemberOf(DeletesTag())).*MemberOf(UnreadRemovalsTag());
}

// The kernel's lookups of each inode.
struct LifetimesTag {};
constexpr auto MemberOf(LifetimesTag);
template struct Expose<LifetimesTag, &DirCacheFS::lookups_>;
struct LookupCountsTag {};
constexpr auto MemberOf(LookupCountsTag);
template struct Expose<LookupCountsTag, &DaemonLifetimes::lookups_>;
inline auto &LookupCounts(DirCacheFS &fs) {
  return (fs.*MemberOf(LifetimesTag())).*MemberOf(LookupCountsTag());
}

// The inodes of which a time that is no time was told.
struct WarnedTag {};
constexpr auto MemberOf(WarnedTag);
template struct Expose<WarnedTag, &DirCacheFS::bad_time_warned_>;
inline auto &BadTimeWarned(DirCacheFS &fs) { return fs.*MemberOf(WarnedTag()); }

struct OptionsTag {};
constexpr auto MemberOf(OptionsTag);
template struct Expose<OptionsTag, &DirCacheFS::opts_>;
inline auto &OptionsOf(DirCacheFS &fs) { return fs.*MemberOf(OptionsTag()); }

struct SharedFdOfTag {};
constexpr auto MemberOf(SharedFdOfTag);
template struct Expose<SharedFdOfTag, &DirCacheFS::SharedFdOf>;
inline SharedFd SharedFdOf(DirCacheFS &fs, InodeId id) {
  return (fs.*MemberOf(SharedFdOfTag()))(id);
}

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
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

// Concrete: crux cannot follow a table's hash of any id.
inline constexpr InodeId kId = 7;
// The directory of a new file.
inline constexpr InodeId kParent = 1;

// A request that names something in kParent, with nothing else of it set.
struct RequestHeaderTag {};
constexpr auto MemberOf(RequestHeaderTag);
template struct Expose<RequestHeaderTag, &FuseRequest::header_>;
class NamedRequest {
 public:
  NamedRequest() {
    new (&(value().*MemberOf(RequestHeaderTag())))
        RequestHeader{.nodeid = kParent};
  }
  FuseRequest &value() { return request_.value; }

 private:
  Storage<FuseRequest> request_;
};

// The cache's mark, of which only Remove, a stub (open_stubs.cc), and IsGone
// are called: that reads a zero, false, and decides only what is logged.
union Mark {
  Mark() : zeros() {}
  Mark(const Mark &) = delete;
  Mark &operator=(const Mark &) = delete;
  Mark(Mark &&) = delete;
  Mark &operator=(Mark &&) = delete;
  ~Mark() {}
  std::array<std::byte, sizeof(CacheMark)> zeros;
  CacheMark value;
};

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t inode) override;
};

// One that is open, from the stub that opens the file.
inline FileDescriptor NewDescriptor(Context &ctx, int flags = O_RDONLY) {
  AssertMayWaitForDisk();
  Request state;
  g_open.all_succeed = true;
  absl::StatusOr<FileDescriptor> made = OpenNodeToServe(ctx, state, kId, flags);
  g_open.all_succeed = false;
  return *std::move(made);
}

// The file as it is before the open.
struct Before {
  int refs = 0;
  int writable_refs = 0;
  bool removed = false;
  bool written = false;
  bool held_on = false;
  // A delete of its row was refused, and has a descriptor.
  bool refused = false;
  bool refused_holds = false;
  bool exists = false;
  // Its hold has a row.
  bool held = false;
  // Whether the rows had the invariant (AnyFile's `without`).
  bool invariant = false;
  // No read moves an access time: noatime, where the mount decides.
  bool reads_move_nothing = false;
  KernelHeld kernel;
};

// Any number of opens, and what dcfs has for them.
inline void OpenAlready(Context &ctx, DirCacheFS &fs,
                        const FileDescriptor &device, Before &before) {
  constexpr int kMost = 1 << 30;
  before.refs = static_cast<int>(Any32("refs"));
  before.writable_refs = static_cast<int>(Any32("writable-refs"));
  Assume(before.refs > 0 && before.refs < kMost);
  Assume(before.writable_refs >= 0 && before.writable_refs <= before.refs);
  FileDescriptor object = NewDescriptor(ctx);
  std::optional<BackingId> registration;
  absl::StatusOr<BackingId> registered = BackingId::Register(device, object);
  if (registered.ok()) registration.emplace(*std::move(registered));
  BackingFile file{.fd = HeldFd(std::move(object)),
                   .backing_id = std::move(registration),
                   .writable_refs = before.writable_refs,
                   .refs = before.refs};
  bool writes = before.writable_refs > 0;
  if (writes && Either("has-write-fd")) {
    file.write_fd = HeldFd(NewDescriptor(ctx));
    file.write_fd_appends = Either("appends");
  }
  BackingFiles(fs).emplace(kId, Held<BackingFile>(std::move(file)));
  if (writes) OpenForWrite(fs).insert(kId);
}

// Whether dcfs has it as a written file. (A note of a row that was given back
// says nothing once the removed object's record is gone.)
inline bool IsAWrittenFile(DirCacheFS &fs) {
  return Any(Written(fs).Contains(kId),
             All(RemovedObjects(fs).Contains(kId),
                 RemovedObjects(fs).identities().Reinstated(kId)));
}

// The file, `rows` of it, and what dcfs has of it in memory; `writing`, whether
// an open of it may write.
inline ObjectState ObjectIn(DirCacheFS &fs, const FileRows &rows,
                            bool reads_move_nothing, bool writing) {
  ObjectState file = StateOf(rows);
  // (One whose last release could not be recorded stays in OpenFilesHeld.)
  file.open = SharedFdOf(fs, kId).held;
  file.written = IsAWrittenFile(fs);
  file.unseen = Any(g_open.suspect, g_open.files_unseen,
                    OpenFilesHeld(fs).contains(kId), writing, file.written);
  file.to_be_deleted = RefusedDeletes(fs).contains(kId);
  // (Of one that is not open any more nothing is missing.)
  file.unrecorded =
      All(!writing, !file.written,
          Any(!file.open, All(UnmarkedHolds(fs).contains(kId),
                              Any(g_open.mark_gone, reads_move_nothing))));
  return file;
}
inline ObjectState ObjectIn(DirCacheFS &fs, const FileRows &rows,
                            bool reads_move_nothing) {
  return ObjectIn(fs, rows, reads_move_nothing,
                  /*writing=*/OpenForWrite(fs).contains(kId));
}

// The kernel may have stored to a file that dcfs has as one written to. (Not
// one that has no link, or is removed and has no row: a power cut leaves
// nothing of it, or its removal undone, which the removal's dirty row tells the
// next start: change-not-owed.)
inline void MayBeStoredTo(DirCacheFS &fs, bool writing) {
  if (g_open.links_there == 0) return;
  if (!g_open.exists && RemovedObjects(fs).Contains(kId)) return;
  if (!writing && !IsAWrittenFile(fs)) return;
  g_open.store_unsynced = true;
  g_open.current = false;
  g_open.on_disk.current = false;
}
inline void MayBeStoredTo(DirCacheFS &fs) {
  MayBeStoredTo(fs, /*writing=*/OpenForWrite(fs).contains(kId));
}

// What the invariant says of a removed object's record beside its rows
// (cache_invariant.h knows of none).
inline void EachClauseOfItsRecord(DirCacheFS &fs, ClauseSink says) {
  bool removed = RemovedObjects(fs).Contains(kId);
  const FileRows &on_disk = g_open.on_disk;
  // Only ReinstateInode gives it a row, and notes that.
  says(Any(!removed, !g_open.exists,
           RemovedObjects(fs).identities().Reinstated(kId)),
       "removed-one-with-a-row-unnoted");
  // What the disk still has of its row before: that of an object with no link,
  // or with its removal's dirty row (change-not-owed). (One with neither got a
  // link again behind dcfs, which owes nothing for that: through dcfs only an
  // O_TMPFILE's file can, whose row never knew its attributes.)
  says(Any(!removed, !on_disk.exists, !on_disk.known, on_disk.mutation_row,
           g_open.links_there == 0),
       "removed-ones-old-row-not-owed");
}

// What it says of a file that others than this run's opens may change unseen.
// (Of those that are open known-though-stored-to-unseen has exceptions.)
inline void TheClauseOfOthers(ClauseSink says) {
  says(Any(!g_open.known, All(!g_open.suspect, !g_open.files_unseen)),
       "known-though-others-may-change-it");
}

// Any rows and any file, that are as the invariant (cache_invariant.h) says of
// what dcfs has in memory.
inline FileRows AnyRows() {
  FileRows rows;
  rows.exists = Either("exists");
  rows.known = All(rows.exists, Either("known"));
  rows.current = Either("current");
  rows.links = Any64("row-links");
  rows.held = All(rows.exists, Either("held"));
  rows.held_written = All(rows.held, Either("held-written"));
  rows.mutation_row = Either("mutation-row");
  rows.store_row = Either("store-row");
  return rows;
}
inline void AnyRowsAtAll() {
  static_cast<FileRows &>(g_open) = AnyRows();
  g_open.on_disk = AnyRows();
  g_open.links_there = Any64("links");
  g_open.change_unsynced = Either("change-unsynced");
  g_open.store_unsynced = Either("store-unsynced");
}
inline void AnyRowsWithTheInvariant(DirCacheFS &fs, Before &before,
                                    std::string_view without) {
  AnyRowsAtAll();
  MayBeStoredTo(fs);
  ObjectState file = ObjectIn(fs, g_open, before.reads_move_nothing);
  AllClauses clauses(without);
  AllClauses all;
  EachClause(file, clauses);
  EachClause(file, all);
  before.invariant = all.hold();
  EachClauseOnDisk(StateOf(g_open.on_disk), clauses);
  EachClauseOfItsRecord(fs, clauses);
  TheClauseOfOthers(clauses);
  // A sync point keeps the row of a file that is open for writing.
  clauses(
      Any(!g_open.exists, !OpenForWrite(fs).contains(kId), g_open.mutation_row),
      "written-to-and-not-dirty");
  Assume(clauses.hold());
}

// `released` is what the last release of the written file found of it. What was
// stored before that is owed.
inline void ReleasedBefore(DirCacheFS &fs,
                           const WrittenFiles::StoreFields &released) {
  Written(fs).NoteReleased(kId, released);
  g_open.released = released;
  g_open.unsynced_at_release = Either("unsynced-at-the-release");
  Assume(Any(!g_open.exists, !g_open.unsynced_at_release, g_open.mutation_row,
             g_open.store_row));
}

// What a start relies on, of the database as a stop or a power cut leaves it.
inline void CheckWhatTheNextStartReliesOn() {
  auto check = [](bool holds, std::string_view name) {
    Check(holds, name.data());
  };
  EachClauseOnDisk(StateOf(g_open), check);
  EachClauseOnDisk(StateOf(g_open.on_disk), check);
}

// The invariant, if it held before the request, whatever the kernel stored
// meanwhile.
inline void CheckTheInvariant(DirCacheFS &fs, const Before &before) {
  MayBeStoredTo(fs);
  auto check = [&](bool holds, std::string_view name) {
    Check(Any(holds, !before.invariant), name.data());
  };
  EachClause(ObjectIn(fs, g_open, before.reads_move_nothing), check);
  EachClauseOnDisk(StateOf(g_open.on_disk), check);
  EachClauseOfItsRecord(fs, check);
  TheClauseOfOthers(check);
  check(
      Any(!g_open.exists, !OpenForWrite(fs).contains(kId), g_open.mutation_row),
      "written-to-and-not-dirty");
}

// Any state (with `others`, of a file that is open) of the file's rows and of
// dcfs's tables that has the invariant, but perhaps for the clause `without`.
inline Before AnyFile(Context &ctx, DirCacheFS &fs,
                      const FileDescriptor &device, bool others,
                      std::string_view without = "") {
  Before before;
  if (others) OpenAlready(ctx, fs, device, before);
  bool writes = before.writable_refs > 0;
  before.removed = Either("removed");
  if (before.removed) {
    RemovedObjects(fs).Keep(
        AnswerMark(ctx.answers, kId), kId,
        {.row = {}, .fd = HeldFd(NewDescriptor(ctx, O_PATH))});
  }
  before.written = !before.removed && (writes || Either("written"));
  if (before.written) Written(fs).Add(AnswerMark(ctx.answers, kId), kId);
  // A last release that failed leaves the file held.
  before.held_on = before.refs > 0 || Either("held-on");
  if (before.held_on) OpenFilesHeld(fs).insert(kId);
  if (before.held_on && Either("unmarked")) UnmarkedHolds(fs).insert(kId);
  before.refused = Either("refused-delete");
  if (before.refused) {
    std::optional<FileDescriptor> object;
    before.refused_holds = Either("refused-held");
    if (before.refused_holds) object = NewDescriptor(ctx);
    RefusedDeletes(fs).emplace(kId, HeldFd(std::move(object)));
  }
  g_open.mark_gone = Either("mark-gone");
  before.reads_move_nothing =
      ctx.atime == AtimePolicy::kNever && ctx.filesystem.mount_flags_rule_atime;
  // (A removed object whose row came back: SettleReinstated could not read it.)
  if (before.removed && Either("row-given-back")) {
    RemovedObjects(fs).identities().NoteReinstated(AnswerMark(ctx.answers, kId),
                                                   kId);
  }
  AnyRowsWithTheInvariant(fs, before, without);
  before.exists = g_open.exists;
  before.held = g_open.held;
  before.kernel = g_open.kernel;
  return before;
}

// What an open that was replied keeps for its syncs and its close, but its
// sync_flags (CheckItsSyncFlags).
inline void CheckWhatItKeeps(const Context &ctx, const OpenFile &open) {
  Check(open.write_errors_seen == g_open.told_so_far, "told-of-too-much");
  // The kernel leaves out the FLUSH exactly of an open that cannot write, and
  // of one that has no pages in its cache and whose close can tell of no write.
  bool tells = !g_open.with_backing_id || ctx.filesystem.flushes_at_close;
  Check(g_open.no_flush == !(open.writable && tells), "another-flush");
}

// Apart, as crux itself fails on it, with an assertion of What4 and no path
// run, after an Open and after some creates beside other opens.
inline void CheckItsSyncFlags(const OpenFile &open, uint32_t flags) {
  Check(std::cmp_equal(open.sync_flags, flags & O_SYNC), "another-sync");
}

// The DirCacheFS, whose end is no part of a proof. At most `max_held` written
// files may hold a descriptor.
class World {
 public:
  explicit World(size_t max_held = 1) {
    g_open.id = kId;
    g_open.ctx = &ctx_.value;
    g_open.told_so_far = Any64("told-so-far");
    new (&ctx_.value) Context{
        .db = db_.value, .mounts = mounts_.value, .rng = numbers_.value};
    ctx().kernel_cache = &kernel_;
    ctx().events = &events_;
    ctx().mark = &mark_.value;
    ctx().now = [] { return absl::UnixEpoch(); };
    if (Either("noatime")) ctx().atime = AtimePolicy::kNever;
    ctx().filesystem.mount_flags_rule_atime = Either("mount-flags-rule");
    ctx().filesystem.flushes_at_close = Either("flushes");
    ctx().filesystem.has_inode_flags = Either("flags");
    new (&options_.value) DirCacheFS::Options();
    options_.value.max_held_fds = max_held;
    new (&fs_.value) DirCacheFS(ctx(), options_.value, absl::UnixEpoch());
    fs().set_device(device_);
  }
  World(const World &) = delete;
  World &operator=(const World &) = delete;
  World(World &&) = delete;
  World &operator=(World &&) = delete;
  ~World() = default;

  Context &ctx() { return ctx_.value; }
  DirCacheFS &fs() { return fs_.value; }
  const FileDescriptor &device() const { return device_; }

 private:
  Storage<sqlite3::Connection> db_;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts_;
  Storage<absl::BitGen> numbers_;
  Storage<Context> ctx_;
  Mark mark_;
  Kernel kernel_;
  ProtocolEvents events_;
  Storage<DirCacheFS::Options> options_;
  Storage<DirCacheFS> fs_;
  FileDescriptor device_;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_
