// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PROTOCOL_EVENTS_H_
#define DCFS_PROTOCOL_EVENTS_H_

// The protocol events: one call for each step of the write-through protocol
// that formal/dcfs.tla models (a mutation's phase 1, its backing syscall and
// its phase 3, a fill's read and commit, an answer served from the cache, a
// sync point, startup recovery, clean shutdown), plus the request frames
// that tell which steps belong to one request. Trace validation
// (formal/Trace.tla) records them and checks that the sequence is a behavior
// of the model; formal/README.md ("Trace validation") maps each event to the
// model action it stands for and the docs/design.md section that describes
// it.
//
// Production code calls them through Context::events, which is
// NoProtocolEvents() (every method does nothing) in every production
// binary: main.cc gets its implementation from MainProtocolEvents(), which
// protocol_events_main.cc defines as the no-op, and which the testonly
// recording build (//dcfs:main_static_traced) links from
// dcfs/testonly/main_recorder.cc instead. Unit tests set Context::events
// themselves.
//
// Where a call goes matters more than what it carries: an event emitted at
// the wrong point would make the trace a behavior of the model while the
// code does something else. Each call site says which model step it marks;
// the rule is that the call comes right after the code that the model's
// step stands for, with no backing syscall (no suspension point, under
// coroutines) in between. Arguments that cost something to build (listings,
// child ids) are passed as callbacks the no-op never calls.
//
// Every method has an empty default body, so an implementation overrides
// only what it records. Methods take the Context so that a recorder can read
// the cache's state at that moment; they must not write to it.
//
// The one testonly observer of dcfs (step 26.4b): besides the protocol
// events, the same interface carries the runtime invariant checks' hooks
// (step 26.2; dcfs/testonly/invariant_checker.h) and the cost counters
// (SQLite steps and transactions; the requests are the checks' request
// frames). The testonly builds install the recorder, the checker and the
// counter together (dcfs/testonly/observers.h fans one call out to each);
// production pays one call to an empty function per hook.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/source_location.h"
#include "bedrock/escape.h"
// Ino, Lifetime and LifetimeStep are this interface's as much as the
// lifetime table's; they live apart so that the table needs none of this
// header's dependencies.
#include "dcfs/lifetime.h"  // IWYU pragma: export

namespace dcfs {

struct Context;

// The FUSE operation a request frame serves.
enum class Op {
  kOther,
  kLookup,
  kGetattr,
  kSetattr,
  kReadlink,
  kMknod,
  kMkdir,
  kUnlink,
  kRmdir,
  kSymlink,
  kRename,
  kLink,
  kOpen,
  kRead,
  kWrite,
  kFlush,
  kRelease,
  kFsync,
  kOpendir,
  kReaddir,
  kReaddirplus,
  kReleasedir,
  kFsyncdir,
  kStatfs,
  kSetxattr,
  kGetxattr,
  kListxattr,
  kRemovexattr,
  kAccess,
  kCreate,
  kFallocate,
  kCopyFileRange,
  kLseek,
  kIoctl,
  kTmpfile,
  // A LINK of an unnamed O_TMPFILE file (DirCacheFS::IsUnnamedTmpfile):
  // to the new parent, a create (the model's "linkcreate", step 23.4).
  kLinkTmpfile,
  // FORGET and BATCH_FORGET: no protocol-event frame is opened for them
  // (they change nothing the model has); only the invariant checks'
  // request frames (CheckRequestBegin) name them.
  kForget,
  kBatchForget,
  // Not an operation: the number of them, for code that visits every one (the
  // cost counter's line for each). Keep it last.
  kCount,
};

template <typename Sink>
void AbslStringify(Sink &sink, Op op) {
  switch (op) {
    case Op::kOther:
      sink.Append("Other");
      return;
    case Op::kLookup:
      sink.Append("Lookup");
      return;
    case Op::kGetattr:
      sink.Append("Getattr");
      return;
    case Op::kSetattr:
      sink.Append("Setattr");
      return;
    case Op::kReadlink:
      sink.Append("Readlink");
      return;
    case Op::kMknod:
      sink.Append("Mknod");
      return;
    case Op::kMkdir:
      sink.Append("Mkdir");
      return;
    case Op::kUnlink:
      sink.Append("Unlink");
      return;
    case Op::kRmdir:
      sink.Append("Rmdir");
      return;
    case Op::kSymlink:
      sink.Append("Symlink");
      return;
    case Op::kRename:
      sink.Append("Rename");
      return;
    case Op::kLink:
      sink.Append("Link");
      return;
    case Op::kOpen:
      sink.Append("Open");
      return;
    case Op::kRead:
      sink.Append("Read");
      return;
    case Op::kWrite:
      sink.Append("Write");
      return;
    case Op::kFlush:
      sink.Append("Flush");
      return;
    case Op::kRelease:
      sink.Append("Release");
      return;
    case Op::kFsync:
      sink.Append("Fsync");
      return;
    case Op::kOpendir:
      sink.Append("Opendir");
      return;
    case Op::kReaddir:
      sink.Append("Readdir");
      return;
    case Op::kReaddirplus:
      sink.Append("Readdirplus");
      return;
    case Op::kReleasedir:
      sink.Append("Releasedir");
      return;
    case Op::kFsyncdir:
      sink.Append("Fsyncdir");
      return;
    case Op::kStatfs:
      sink.Append("Statfs");
      return;
    case Op::kSetxattr:
      sink.Append("Setxattr");
      return;
    case Op::kGetxattr:
      sink.Append("Getxattr");
      return;
    case Op::kListxattr:
      sink.Append("Listxattr");
      return;
    case Op::kRemovexattr:
      sink.Append("Removexattr");
      return;
    case Op::kAccess:
      sink.Append("Access");
      return;
    case Op::kCreate:
      sink.Append("Create");
      return;
    case Op::kFallocate:
      sink.Append("Fallocate");
      return;
    case Op::kCopyFileRange:
      sink.Append("CopyFileRange");
      return;
    case Op::kLseek:
      sink.Append("Lseek");
      return;
    case Op::kIoctl:
      sink.Append("Ioctl");
      return;
    case Op::kTmpfile:
      sink.Append("Tmpfile");
      return;
    case Op::kLinkTmpfile:
      sink.Append("LinkTmpfile");
      return;
    case Op::kForget:
      sink.Append("Forget");
      return;
    case Op::kBatchForget:
      sink.Append("BatchForget");
      return;
    case Op::kCount:
      break;
  }
  sink.Append("Other");
}

// A request as it arrived: `ino` is the inode it names (the parent for a
// namespace operation), `name` its name argument; `newparent`/`newname`
// for a rename or link (for a link, `ino` is the source). The views are
// valid until RequestBegin returns.
struct ProtocolRequest {
  Op op = Op::kOther;
  Ino ino = 0;
  std::string_view name = {};
  Ino newparent = 0;
  std::string_view newname = {};
  unsigned int flags = 0;  // rename flags; an ioctl's command; setattr's to_set
  int64_t offset = 0;      // readdir offset
  int ioctl_arg = 0;       // an FS_IOC_SETFLAGS's flags (FUSE sends an int)
  uint64_t unique =
      0;  // the FUSE header's unique; 0 if no SessionLoop published one

  template <typename Sink>
  friend void AbslStringify(Sink &sink, const ProtocolRequest &request) {
    std::string out = absl::StrCat(request.op, "(ino=", request.ino);
    if (!request.name.empty()) {
      absl::StrAppend(&out, ", name=\"", EscapeBytes(request.name), "\"");
    }
    if (!request.newname.empty()) {
      absl::StrAppend(&out, ", newparent=", request.newparent, ", newname=\"",
                      EscapeBytes(request.newname), "\"");
    }
    absl::StrAppend(&out, ")");
    sink.Append(out);
  }
};

// What a probe of a name read: the object it holds (by its backing inode
// number and birth time, which is what a recorder compares with the cached
// rows), nothing, or a refused mount/subvolume boundary. The birth time
// carries P2's decision (KnownBtime): btime_known says the statx
// set STATX_BTIME, the epoch included; when it is false the fields spell
// nothing (0,0), whatever the reply held there -- a value the backing did
// not report is never traced as known.
struct NameProbe {
  // kUnprobed: named by a listing whose request was interrupted before this
  // name's probe.
  enum class Kind { kPresent, kAbsent, kRefused, kUnprobed };
  Kind kind = Kind::kAbsent;
  uint64_t ino = 0;
  bool btime_known = false;
  int64_t btime_sec = 0;
  uint32_t btime_nsec = 0;
};

// A file's shared backing descriptor (DirCacheFS::BackingFile), as an open
// or a release left it. For the revalidation model (formal/reval.tla).
struct SharedFd {
  enum class WriteFd { kNone, kPlain, kAppend };
  bool held = false;                  // some open of the file is outstanding
  WriteFd write_fd = WriteFd::kNone;  // the write fd beside it, if one is kept
  int refs = 0;                       // the outstanding opens
  int writable_refs = 0;              // ... that may write
};

// What dcfs keeps for a nodeid now (Lifetime: dcfs/lifetime.h).
using LifetimeFn = absl::FunctionRef<Lifetime()>;

// DirCacheFS's in-memory bookkeeping, read-only, as the runtime invariant
// checks' hooks (ProtocolEvents::CheckRequestEnd and the others) see it at a
// moment the daemon is between two steps. DirCacheFS implements it
// (DirCacheFS::bookkeeping(), which fuse_dispatch.cc passes to the hooks); the
// no-op observer never calls it, so production pays nothing. What the
// observer sees is a view, never the maps: an observer checks it, a fake
// can stand in for it.
class Bookkeeping {
 public:
  // The counts of a nodeid's shared backing file (DirCacheFS::BackingFile).
  struct SharedFile {
    int refs = 0;           // its outstanding opens
    int writable_refs = 0;  // ... that may write
  };

  // Copyable and movable: FakeBookkeeping, a value, derives from it.
  Bookkeeping() = default;
  Bookkeeping(const Bookkeeping &) = default;
  Bookkeeping &operator=(const Bookkeeping &) = default;
  Bookkeeping(Bookkeeping &&) = default;
  Bookkeeping &operator=(Bookkeeping &&) = default;
  virtual ~Bookkeeping();

  // The kernel's lookups dcfs counted for `id` (DirCacheFS::lookups_);
  // nullopt: no entry.
  virtual std::optional<uint64_t> Lookups(Ino id) const = 0;
  virtual size_t LookupEntries() const = 0;
  virtual void ForEachLookup(
      absl::FunctionRef<void(Ino, uint64_t)> each) const = 0;

  // The inodes that had a writable open during the run (written_): whether
  // `id` has an entry, and for each entry whether it holds a descriptor.
  virtual bool IsWritten(Ino id) const = 0;
  virtual size_t WrittenEntries() const = 0;
  virtual void ForEachWritten(
      absl::FunctionRef<void(Ino, bool holds_descriptor)> each) const = 0;
  // The descriptors written_ holds (held_fds_) and the most it may hold.
  virtual size_t HeldFdCount() const = 0;
  virtual size_t HeldFdLimit() const = 0;

  // The inodes with a writable open outstanding (open_for_write_).
  // `OpenForWriteSet` identifies the set Context::open_for_write must
  // point at.
  virtual bool IsOpenForWrite(Ino id) const = 0;
  virtual size_t OpenForWriteEntries() const = 0;
  virtual void ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const = 0;
  virtual const void *OpenForWriteSet() const = 0;

  // The objects removed while the kernel holds their nodeid (removed_).
  virtual bool IsRemoved(Ino id) const = 0;
  virtual size_t RemovedEntries() const = 0;
  virtual void ForEachRemoved(absl::FunctionRef<void(Ino)> each) const = 0;

  // The shared backing files of the open inodes (backing_files_).
  virtual std::optional<SharedFile> SharedFileOf(Ino id) const = 0;
  virtual void ForEachSharedFile(
      absl::FunctionRef<void(Ino, const SharedFile &)> each) const = 0;

  // The open files the kernel holds (open_files_: each OPEN, CREATE or
  // TMPFILE replied and not yet released): each one's inode, and whether
  // it may write.
  virtual void ForEachOpenFile(
      absl::FunctionRef<void(Ino, bool writable)> each) const = 0;
};

// What OpenNode found when it reopened a row's handle, for the identity
// model (formal/ident.tla): the row's recorded identity and what the
// reopened object reported, which a recorder compares. 0 is "unknown" for
// a generation, as in the cache; the birth times carry their known flags
// (KnownBtime, the epoch included), so a known epoch differs from
// an unknown one and from another known birth time.
struct IdentityCheck {
  enum class Outcome {
    kServed,       // the object matches the row: served
    kStaleHandle,  // the handle answered ESTALE, and the object is gone
    kMismatch,     // it reached another object (VerifyBackingIdentity)
  };
  Outcome outcome = Outcome::kServed;
  uint64_t row_ino = 0;
  uint64_t row_gen = 0;
  bool row_btime_known = false;
  int64_t row_btime_sec = 0;
  int64_t row_btime_nsec = 0;
  // The reopened object's (kStaleHandle: none). found_gen is 0 if it was
  // not read: another inode number, or a row without a generation. An
  // unreported birth time zeroes found_btime_sec and found_btime_nsec
  // with its flag, as NameProbe's fields do above.
  uint64_t found_ino = 0;
  uint64_t found_gen = 0;
  bool found_btime_known = false;
  int64_t found_btime_sec = 0;
  int64_t found_btime_nsec = 0;
};

// ProtocolEvents::Replied's errno for a request whose handler returned OK
// without replying (no errno is negative).
inline constexpr int kNotReplied = -1;

// ProtocolEvents::BackingCall's `what` for a call on a pinned subvolume
// root: its statx (DirCacheFS::PinnedRootStat) and its handle's reopen
// (CheckPinLive). The pin keeps the root and its inode in memory,
// so neither reads the disk (kernel_facts_btrfs_subvol_reads_test's
// DecodingAPinnedRootsHandleReadsNothingAndSeesItsEnd).
inline constexpr std::string_view kPinnedRootCall = "PinnedRootCall";

// The decision LookupOrPopulate takes after reading the cache.
enum class LookupOutcome {
  kFound,     // served from the cache: present
  kNegative,  // served from the cache: absent
  kRefused,   // served from the cache: a refused boundary (EXDEV)
  kResolve,   // ResolveName: unknown in a complete listing, or a name past
              // the backing's limit (whatever the cache holds)
  kPopulate,  // unknown, listing incomplete: PopulateDirectory
};

// What LookupOrPopulate answers a name with.
enum class LookupAnswer {
  kFound,     // the child
  kNegative,  // absent
  kRefused,   // a refused boundary: its stub
};

// Calls `each(name, probe)` for every name a listing read.
using ListingFn = absl::FunctionRef<void(
    absl::FunctionRef<void(std::string_view name, const NameProbe &probe)>
        each)>;
// Calls `each(id)` for a set of inode ids.
using IdsFn = absl::FunctionRef<void(absl::FunctionRef<void(Ino id)> each)>;

class ProtocolEvents {
 public:
  ProtocolEvents() = default;
  ProtocolEvents(const ProtocolEvents &) = delete;
  ProtocolEvents &operator=(const ProtocolEvents &) = delete;
  ProtocolEvents(ProtocolEvents &&) = delete;
  ProtocolEvents &operator=(ProtocolEvents &&) = delete;
  virtual ~ProtocolEvents();

  // --- Frames ---------------------------------------------------------
  //
  // Which events belong to one request (model: one request slot). Begin
  // and End nest; use the RAII scopes below. Each End gets the status the
  // frame returned (OK unless the code told its scope otherwise, with
  // Finish): a recorder ends a request that failed differently from one
  // that succeeded without the steps it should have taken.

  // A FUSE request (fuse_dispatch.cc), from dispatch to reply. The status is
  // what was replied (OK also for a reply sent by the handler itself).
  virtual void RequestBegin(Context & /*ctx*/,
                            const ProtocolRequest & /*request*/) {}
  virtual void RequestEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}
  // The request's reply was sent (fuse_dispatch.cc's Serve, right after it,
  // before RequestEnd): `errnum` is the errno it carried, 0 for a reply that
  // is not an error, or kNotReplied if the handler returned OK
  // without replying (~FuseRequest then sends ECOMM). Model: the errno class
  // of the request's reply (ReplyObservable, step 12.7b).
  virtual void Replied(Context & /*ctx*/, int /*errnum*/) {}

  // DirCacheFS::FreshAttr: the attributes of `id` were read from the cache
  // and are `valid` (served) or not (refreshed: RefreshBegin follows).
  // Model: Arrive of a getattr (GAFrom), or Readdirplus's check of "."'s
  // attributes (part of RDFrom).
  virtual void GetattrBegin(Context & /*ctx*/, Ino /*id*/, bool /*valid*/) {}
  virtual void GetattrEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}

  // LookupOrPopulate(parent, name). Model: a LookupOrPopulate
  // (LK and what follows): a lookup request's, an unlink's or a rename's
  // resolve, or a failed mutation's re-resolve.
  virtual void LookupBegin(Context & /*ctx*/, Ino /*parent*/,
                           std::string_view /*name*/) {}
  virtual void LookupEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}
  // LookupOrPopulate answers `name`, just before it returns: kFound with
  // the child, kNegative, or kRefused with the stub. Model: the answer the
  // request's reply carries (ReplyObservable, step 12.7b).
  virtual void LookupAnswered(Context & /*ctx*/, Ino /*parent*/,
                              std::string_view /*name*/,
                              LookupAnswer /*answer*/, Ino /*child*/) {}

  // RefreshAttrs/RefreshAttrsFromFd of `id`, from its fill
  // snapshot (taken right after this call) to its end. Model: the statx and
  // the fill that end a getattr, a readdirplus or a mutation (GA_stat ...
  // R_fill).
  virtual void RefreshBegin(Context & /*ctx*/, Ino /*id*/) {}
  virtual void RefreshEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}

  // SyncBacking (a sync point), from before BeginSync to
  // its return. Model: a sync request (S1, S2).
  virtual void SyncBegin(Context & /*ctx*/) {}
  virtual void SyncEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}

  // A recovering start's re-read of the listing of `dir`, or of names it lost
  // there (Startup's RereadRecovered), from before its first step to its end,
  // after the probe (RecoveryDone). Model: a readdir of `dir` arriving then and
  // answered (RDFrom ... its reply): the start acts as a READDIR would.
  virtual void RereadBegin(Context & /*ctx*/, Ino /*dir*/) {}
  virtual void RereadEnd(Context & /*ctx*/, const absl::Status & /*status*/) {}

  // --- Reading the cache and the backing filesystem ------------------

  // LookupOrPopulate read the cache and decided (`listed`: whether the
  // listing was complete, for an unknown name). Model: LookupStep (or the
  // Arrive of a lookup, unlink or rename): serve, ResolveProbe next, or
  // PopulateRead next. `child` is the cached row for kFound.
  virtual void LookupDecided(Context & /*ctx*/, Ino /*parent*/,
                             std::string_view /*name*/,
                             LookupOutcome /*outcome*/, Ino /*child*/) {}

  // ResolveName's probe of `name` read what it holds (ProbeChild, right
  // after its openat and statx: the read; the identity cannot change after
  // it). Model: ResolveProbe (the fill snapshot and the probe).
  virtual void ResolveProbed(Context & /*ctx*/, Ino /*parent*/,
                             std::string_view /*name*/,
                             const NameProbe & /*probe*/) {}

  // The transaction of ResolveName, or of the ResolveNames that `name` is of
  // (then once for each), committed: the name was recorded iff
  // `recorded` (CanFill of `parent`). `snapshot` is the fill
  // snapshot (FillSnapshot::seq). Model: ResolveCommit.
  virtual void ResolveCommitted(Context & /*ctx*/, Ino /*parent*/,
                                std::string_view /*name*/,
                                uint64_t /*snapshot*/, bool /*recorded*/) {}

  // A request answers with what it read of `id` from the backing though
  // recording it failed (AnswerUnrecorded in backing.h): the record stays
  // unknown. The model has no failing record: its trace of `id` ends here.
  virtual void AnsweredUnrecorded(Context & /*ctx*/, Ino /*id*/,
                                  const absl::Status & /*recorded*/) {}

  // Inside a listing's or a resolve's transaction (RecordChild): the row of
  // `child`, an entry of `dir`, was upserted (inserted iff `created`, which
  // a removed record's nodeid given its row back is too, row F1632; then
  // born dirty if `dir` has a mutation's mark, step 23.11), its attributes
  // recorded as current iff `filled` (CanFill, and not open for writing).
  // PopulateCommitted or ResolveCommitted follows once it committed,
  // ResolvesUndone if a resolve's failed.
  // Model: a whole getattr fill of `child` (and, for an inserted row,
  // FLCommit's FillMarks). No trace spec reads `created` as a new nodeid:
  // the trace recorder ignores it; the born-dirty check wants the insert.
  virtual void ChildRowRecorded(Context & /*ctx*/, Ino /*dir*/, Ino /*child*/,
                                bool /*filled*/, bool /*created*/) {}

  // The transaction that was to record names of `dir` was rolled back: no
  // ChildRowRecorded in it holds. Model: none, nothing happened.
  virtual void ResolvesUndone(Context & /*ctx*/, Ino /*dir*/) {}

  // PopulateDirectory took its fill snapshot and the directory's epoch;
  // its reads (getdents64, then a probe of every name) follow. Model: where
  // PopulateRead takes place (see PopulateRead below).
  virtual void PopulateStarted(Context & /*ctx*/, Ino /*dir*/) {}

  // PopulateDirectory's phase A read the whole listing (getdents64 and the
  // probe of every name). Model: PopulateRead, at PopulateStarted: the
  // model reads the listing in one step, the code over several syscalls, at
  // which other requests may run (formal/README.md, "Trace validation").
  virtual void PopulateRead(Context & /*ctx*/, Ino /*dir*/,
                            ListingFn /*listing*/) {}

  // PopulateDirectory's phase B committed; the listing was recorded iff
  // `recorded`. Model: PopulateCommit.
  virtual void PopulateCommitted(Context & /*ctx*/, Ino /*dir*/,
                                 uint64_t /*snapshot*/, bool /*recorded*/) {}

  // A listing of `dir` (DirCacheFS::ListCached, or a recovering start's) was
  // just taken from the cache, up to its first unknown name (`complete`), or
  // could not be: not every name has a row (ListUntilComplete), or a name's was
  // not recorded. Model: ReaddirStep (or the Arrive of a readdir).
  virtual void ListChecked(Context & /*ctx*/, Ino /*dir*/, bool /*complete*/) {}

  // A listing of `dir` met a read that failed: its names are read, and those
  // with no row are recorded as unknown. No model step of dcfs.tla
  // (formal/listing.tla, ReadAlone).
  virtual void NamesReadAlone(Context & /*ctx*/, Ino /*dir*/) {}

  // ResolveNames probes the unknown `name` of the complete listing of `dir`
  // next, for DirCacheFS::ListCached. Model: ReaddirStep (or the Arrive), with
  // ResolveProbe next.
  virtual void ListResolves(Context & /*ctx*/, Ino /*dir*/,
                            std::string_view /*name*/) {}

  // A refresh's statx of `id` returned, or (row F1513) a mutation's
  // phase-3 statx, with the mutation in flight (ReadPhase3Attrs);
  // `bad` if one of its times is no time (StatxTimesAreTimes is
  // false), which nothing records. Model: GetattrStat, ReaddirplusStat,
  // CreateDirStat, UnlinkDirStat, RenameDirStat, AttrChangeDirStat (rdBad).
  virtual void AttrsStatted(Context & /*ctx*/, Ino /*id*/, bool /*bad*/) {}

  // FillAttrs committed; the attributes were recorded iff
  // `recorded` (CanFill). Model: GetattrFill, ReaddirplusFill.
  virtual void AttrsFilled(Context & /*ctx*/, Ino /*id*/, bool /*recorded*/) {}

  // RecordPhase3Attrs wrote `id`'s attributes (a WriteAttrs the
  // mutation owned), inside its mutation's phase-3 transaction, reported
  // there as AttrsFilled is on the listing and resolve paths (the btime
  // note's section 3.5). Model: Refresh.
  virtual void AttrsWritten(Context & /*ctx*/, Ino /*id*/) {}

  // ParentOf(dir) took the fill snapshot for the parent row it is
  // about to record (no model step: where the whole getattr's snapshot is).
  virtual void ParentLookupStarted(Context & /*ctx*/, Ino /*dir*/) {}
  // ParentOf(dir) recorded the parent row `parent` from the backing
  // filesystem, its attributes as current iff `filled` (the code's own
  // decision). `snapshot` is its fill snapshot. Model: a whole getattr
  // fill of that directory.
  virtual void ParentRecorded(Context & /*ctx*/, Ino /*dir*/, Ino /*parent*/,
                              uint64_t /*snapshot*/, bool /*filled*/) {}

  // InitRoot recorded the root's identity and attributes (fresh,
  // at startup); `filled` is false when its statx had a time that is no time,
  // which leaves the attributes unknown. Model: a whole getattr fill of the
  // root (T_GetattrWhole's GetattrWholeUnknown when not filled).
  virtual void RootRecorded(Context & /*ctx*/, bool /*filled*/) {}

  // --- Mutations ------------------------------------------------------

  // BeginMutation committed phase 1 for `ids` (with a WAL fsync iff
  // `synced`) and registered the mutation. Model: the create's Arrive
  // (C1From), UnlinkPhase1, RenamePhase1 (each: the BeginMutation branch).
  virtual void MutationBegun(Context & /*ctx*/, IdsFn /*ids*/,
                             bool /*synced*/) {}

  // The phase-2 syscall of the request's mutation is about to be issued
  // (no model step: a recorder checks that phase 1 has begun).
  virtual void MutationSyscallStarting(Context & /*ctx*/) {}

  // The phase-2 syscall of the request's mutation returned. Model:
  // CreateSyscall, UnlinkSyscall, RenameSyscall, AttrChangeSyscall (a
  // Setattr, Setxattr, Removexattr or flag-setting Ioctl).
  virtual void MutationSyscall(Context & /*ctx*/,
                               const absl::Status & /*status*/) {}

  // RecordNewChild probed the created name (right after its openat and
  // statx, or the openat's ENOENT). Model: CreateProbe.
  virtual void NewChildProbed(Context & /*ctx*/, Ino /*parent*/,
                              std::string_view /*name*/,
                              const NameProbe & /*probe*/) {}

  // Mutation::End, about to change the guards: `owns(id)` is what
  // Mutation::Owns says now (what the phase 3 just committed went by). No
  // model step of its own; MutationEnded follows.
  virtual void MutationEnding(Context & /*ctx*/, IdsFn /*ids*/,
                              absl::FunctionRef<bool(Ino)> /*owns*/) {}
  // Mutation::End changed the guards: the mutation of `ids` is no
  // longer in flight. Model: CreatePhase3, UnlinkPhase3, RenamePhase3
  // (commit, End and the refresh's snapshot), or CreateFailed,
  // UnlinkFailed, RenameFailed.
  virtual void MutationEnded(Context & /*ctx*/, IdsFn /*ids*/) {}

  // RemoveChild or Rename resolved the (source) name: `found` or not
  // (ENOENT). Model: UnlinkPhase1's ENOENT branch, RenameResolveDst.
  virtual void NameResolved(Context & /*ctx*/, Ino /*parent*/,
                            std::string_view /*name*/, bool /*found*/) {}

  // DirCacheFS::ReresolveAfterFailure is about to resolve `name` again.
  // Model: RenameFailed2 for a rename's destination; nothing otherwise.
  virtual void Reresolve(Context & /*ctx*/, Ino /*parent*/,
                         std::string_view /*name*/) {}

  // EndWrites: the writes through `id`'s writable opens ended (a
  // guard event, like Mutation::End). Not modelled (writable opens are a
  // file's, see formal/README.md); recorded so a trace shows it.
  virtual void WritesEnded(Context & /*ctx*/, Ino /*id*/) {}
  // DirCacheFS::CheckDeadConnections: every dead connection of the cache is
  // gone and the files kept for them are closed (formal/dcfs_steps.tla,
  // DeadGone). Counted, so that a guest test can wait for a check it
  // cannot see (it runs at the loop's wake-up after a reply).
  virtual void DeadConnectionsGone(Context & /*ctx*/) {}
  // The daemon's own work after a request (DirCacheFS::RunDueSyncPoint), or a
  // piece of it: whether some is left, which goes on between requests.
  virtual void DaemonWorked(Context & /*ctx*/, bool /*work_left*/) {}

  // --- Files: the revalidation model (formal/reval.tla) --------------
  //
  // Not the main model's: a file's shared backing descriptor, its access
  // mode and its write descriptor, which reval.tla models together with
  // the flag and mode changes that should make dcfs ask the backing
  // filesystem again. A recorder projects these, with the SETATTR and
  // IOCTL request frames of the same file, onto one trace per file.

  // DirCacheFS::Open of file `id` with open flags `flags`, or the open a
  // Create or Tmpfile makes (only when it succeeds), ended with `status`
  // (OK: the open was granted; Open refuses with EPERM where the backing
  // file's flags do). `shared`: a shared backing fd existed when it began;
  // `after`: the shared backing fd now. Model: OpenF.
  virtual void FileOpened(Context & /*ctx*/, Ino /*id*/, int /*flags*/,
                          bool /*shared*/, const absl::Status & /*status*/,
                          const SharedFd & /*after*/) {}
  // DirCacheFS::Release of an open of `id` (one that may write iff
  // `writable`) ended; `after`: the shared backing fd now. Model: ReleaseF.
  virtual void FileReleased(Context & /*ctx*/, Ino /*id*/, bool /*writable*/,
                            const SharedFd & /*after*/) {}

  // --- Nodeids: the lifetime model (formal/lifetime.tla) ------------
  //
  // Not the main model's: the kernel's lookup counts as dcfs counts them,
  // and what dcfs keeps for a nodeid (its row, a removed record, the
  // written_ entry and its held descriptor, open files) at each step that
  // changes them. A recorder projects these onto one trace per nodeid.

  // DirCacheFS (or, for kProbed, Startup) finished `step` of
  // nodeid `id` (see LifetimeStep; `arg` is the step's), right
  // after the code the model's step stands for; `after` reads what dcfs
  // keeps for it now. Model: Lookup, Create, Tmpfile, Link (a kLookup of a
  // LINK), Open, Release, Remove and Settle (kRemoved), Forget,
  // ForgetMulti, and Restart's probe (kProbed).
  virtual void LifetimeChanged(Context & /*ctx*/, Ino /*id*/,
                               LifetimeStep /*step*/, uint64_t /*arg*/,
                               LifetimeFn /*after*/) {}
  // DirCacheFS::Destroy let go of every nodeid (the kernel sends no
  // FORGETs at unmount). Model: Destroy.
  virtual void Destroyed(Context & /*ctx*/) {}

  // --- Interrupts (formal/dcfs.tla's Interrupt) ----------------------

  // An interruption point (dcfs/interruption_point.h) found the request being
  // served interrupted: it replies EINTR, a mutation past phase 1 Ending first
  // (MutationEnding/MutationEnded follow) without its phase 3. Model:
  // Interrupt.
  virtual void Interrupted(Context & /*ctx*/) {}

  // --- Identity: the identity model (formal/ident.tla) ----------------
  //
  // Not the main model's: what a reopen of nodeid `id`'s handle reached
  // (OpenNode), right after the decision and before the row of a
  // stale or mismatched one is forgotten. Model: the resolution an Access
  // or a request takes (Resolve), and IdentTrace.tla's resolve step.
  virtual void IdentityResolved(Context & /*ctx*/, Ino /*id*/,
                                const IdentityCheck & /*check*/) {}

  // --- Sync points ----------------------------------------------------

  // BeginSync took its snapshot; the syncfs calls follow. Model: a
  // sync request's Arrive (S1From).
  virtual void SyncSnapshotTaken(Context & /*ctx*/) {}
  // The syncfs calls are about to be issued (no model step: a recorder
  // checks that the snapshot came right before, with nothing between).
  virtual void SyncfsStarting(Context & /*ctx*/) {}
  // The same for one object `id` of a sync point that fsyncs each (SyncPoint):
  // its fsync comes next; then it returned 0. ClearSynced, and SyncCleared,
  // follow it.
  virtual void ObjectSyncing(Context & /*ctx*/, Ino /*id*/) {}
  virtual void ObjectSynced(Context & /*ctx*/, Ino /*id*/) {}
  // Objects made durable with their names by no fsync of their own: new ones,
  // by their directories'; any, by a commit. ClearCovered, and SyncCleared,
  // come next.
  virtual void ObjectsCovered(Context & /*ctx*/,
                              std::span<const int64_t> /*ids*/) {}
  // Every syncfs returned. Model: nothing (the model's syncfs takes effect
  // at S1, which only allows more crash outcomes).
  virtual void SyncfsDone(Context & /*ctx*/) {}
  // ClearDirty committed. Model: SyncClearDirty.
  virtual void SyncCleared(Context & /*ctx*/) {}

  // --- Startup and shutdown -------------------------------------------

  // StartRun is about to recover (the database is as the last run,
  // or the crash, left it). Model: Crash (if the last run did not shut down
  // cleanly) and Restart.
  virtual void RunStarting(Context & /*ctx*/) {}
  // RecoverDirty committed. Model: Recover.
  virtual void Recovered(Context & /*ctx*/) {}
  // StartRun's last transaction (clean_shutdown = 0) committed. Model:
  // StartRun.
  virtual void RunStarted(Context & /*ctx*/) {}
  // Startup's probe of the recovered rows ended (they stay dirty
  // until a sync point, step 12.6b). Model: ProbesDone.
  virtual void RecoveryDone(Context & /*ctx*/) {}
  // FinishRun began (no request is in flight). Model:
  // BeginShutdown.
  virtual void ShutdownBegin(Context & /*ctx*/) {}
  // FinishRun's checkpoint completed. Model: StopCkpt.
  virtual void Checkpointed(Context & /*ctx*/) {}
  // The cache's durable point completed: every commit so far survives a
  // power loss (MakeCacheDurable: the periodic sync point's,
  // after its reply, or an FSYNC's or FSYNCDIR's, before its reply; step
  // 25.28b). Model: CacheDurable.
  virtual void CacheMadeDurable(Context & /*ctx*/) {}
  // FinishRun's clean_shutdown = 1 committed. Model: StopFlag.
  virtual void CleanShutdownRecorded(Context & /*ctx*/) {}
  // F1442: a FS_IOC_SHUTDOWN dcfs forwarded (DirCacheFS::Ioctl) stopped the
  // backing filesystem, with the caller's `flag` (kShutdownDefault,
  // kShutdownLogflush or kShutdownNologflush). Model: BackingStop.
  virtual void BackingStopped(Context & /*ctx*/, uint32_t /*flag*/) {}

  // --- Steps the model does not have ---------------------------------

  // ReconcileAttrs adopted an out-of-band change of `id`.
  virtual void OutOfBandChange(Context & /*ctx*/, Ino /*id*/) {}
  // InvalidateInode/DeleteInode is about to delete `id`'s row,
  // inside its transaction (which may be nested in a caller's): every
  // dentry that points at it will become unknown.
  virtual void InodeForgetting(Context & /*ctx*/, Ino /*id*/) {}
  // ... and deleted it (the caller's transaction, if any, has not
  // committed yet).
  virtual void InodeForgotten(Context & /*ctx*/, Ino /*id*/) {}

  // --- The runtime invariant checks' hooks (step 26.2) ------------------
  //
  // dcfs/testonly/invariant_checker.h checks at each; nothing records them.
  // The hooks that look at DirCacheFS's own state get its Bookkeeping
  // view (DirCacheFS::bookkeeping()).

  // A syscall that can reach the backing filesystem, or a call into code
  // without a Context that makes such syscalls, named `what`, is about to
  // be made. backing.cc calls it before each one it makes from a function
  // holding a Context, and DirCacheFS before each call of a backing.h
  // helper that takes only a descriptor (ReadFile, StatFd, ...).
  // Code without a Context cannot open a transaction (the cache database
  // is reachable only through Context::db), so checking here covers every
  // backing syscall: none can run inside a transaction. `site` is the call
  // site (the step 26.6 fault sweep fails each site's syscalls in turn).
  virtual void BackingCall(Context & /*ctx*/, std::string_view /*what*/,
                           absl::SourceLocation /*site*/) {}

  // fuse_dispatch.cc: a request was dispatched (after the periodic sync point,
  // before its handler), and its reply has been sent; FORGET and
  // BATCH_FORGET included. Requests nest when one runs inside another's
  // backing syscall (the forged-request harness does that today,
  // coroutines will).
  virtual void CheckRequestBegin(Context & /*ctx*/, const Bookkeeping & /*fs*/,
                                 const ProtocolRequest & /*request*/) {}
  virtual void CheckRequestEnd(Context & /*ctx*/, const Bookkeeping & /*fs*/,
                               const ProtocolRequest & /*request*/) {}

  // fuse_dispatch.cc, inside a FORGET's or BATCH_FORGET's frame: the kernel is
  // about to drop `nlookup` of its lookups of nodeid `ino` (before
  // DirCacheFS counts them down).
  virtual void CheckForgetting(Context & /*ctx*/, const Bookkeeping & /*fs*/,
                               uint64_t /*ino*/, uint64_t /*nlookup*/) {}

  // StartRun has recovered the dirty set and started the run
  // (Startup's probe of the recovered rows has not run yet).
  virtual void CheckRunStarting(Context & /*ctx*/) {}

  // Startup is done: StartRun, InitRoot and the probe of the
  // recovered rows, so the state is the one the first request
  // will see.
  virtual void CheckRunStarted(Context & /*ctx*/) {}

  // fuse_dispatch.cc: DESTROY is about to call DirCacheFS::Destroy, which
  // reconciles and empties the written files, the lookups and the removed
  // records: the last moment the bookkeeping is as the run left it.
  virtual void CheckDestroying(Context & /*ctx*/, const Bookkeeping & /*fs*/) {}

  // fuse_dispatch.cc: DESTROY's DirCacheFS::Destroy has returned (the kernel
  // holds no nodeid any more).
  virtual void CheckDestroyed(Context & /*ctx*/, const Bookkeeping & /*fs*/) {}

  // --- Cost counters (step 26.4b) -----------------------------------------
  //
  // From the cache database's Connection (sqlite3::Connection::
  // set_observer), which has no Context.

  // sqlite3::Statement::Step is about to step the statement `sql`.
  virtual void SqliteStep(std::string_view /*sql*/) {}
  // sqlite3::Connection::Transaction began an outermost transaction
  // (BEGIN; a nested one is a SAVEPOINT), committed durably (a WAL fsync)
  // iff `durable` (Durability::kSync).
  virtual void SqliteTransaction(bool /*durable*/) {}
};

// The implementation every production Context uses: records nothing. A
// function-local static, but a stateless one (no members, every method
// empty): nothing is shared through it, which is why it may be one object
// for every Context.
inline ProtocolEvents &NoProtocolEvents() {
  static absl::NoDestructor<ProtocolEvents> none;
  return *none;
}

// The implementation main.cc installs: NoProtocolEvents() in production
// (protocol_events_main.cc); the checker and the counter in the testonly
// checking build (dcfs/testonly/main_invariant_checker.cc), and the recorder
// with them in the testonly recording build (dcfs/testonly/main_recorder.cc).
// Link-time selection: a binary links exactly one.
ProtocolEvents &MainProtocolEvents();

// RAII frames (see ProtocolEvents' frame methods).

class RequestScope {
 public:
  RequestScope(ProtocolEvents &ev, Context &ctx, const ProtocolRequest &request)
      : ev_(ev), ctx_(ctx) {
    ev_.RequestBegin(ctx_, request);
  }
  RequestScope(const RequestScope &) = delete;
  RequestScope &operator=(const RequestScope &) = delete;
  RequestScope(RequestScope &&) = delete;
  RequestScope &operator=(RequestScope &&) = delete;
  ~RequestScope() { ev_.RequestEnd(ctx_, status_); }

  // Records the status the request replied, and returns it.
  absl::Status Finish(absl::Status status) {
    status_ = status;
    return status;
  }

 private:
  ProtocolEvents &ev_;
  Context &ctx_;
  absl::Status status_;
};

// Calls (ev.*begin)(ctx, args...) now and (ev.*end)(ctx, status) at scope
// exit, where status is what Finish was given (OK if it never was).
class Scope {
 public:
  template <typename... BeginArgs, typename... Args>
  Scope(ProtocolEvents &ev, Context &ctx,
        void (ProtocolEvents::*begin)(Context &, BeginArgs...),
        void (ProtocolEvents::*end)(Context &, const absl::Status &),
        Args &&...args)
      : ev_(ev), ctx_(ctx), end_(end) {
    (ev_.*begin)(ctx_, std::forward<Args>(args)...);
  }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
  Scope(Scope &&) = delete;
  Scope &operator=(Scope &&) = delete;
  ~Scope() { (ev_.*end_)(ctx_, status_); }

  // Records the frame's result, and returns it.
  absl::Status Finish(absl::Status status) {
    status_ = status;
    return status;
  }
  template <typename T>
  absl::StatusOr<T> Finish(absl::StatusOr<T> result) {
    status_ = result.status();
    return result;
  }

 private:
  ProtocolEvents &ev_;
  Context &ctx_;
  void (ProtocolEvents::*end_)(Context &, const absl::Status &);
  absl::Status status_;
};
}  // namespace dcfs

#endif  // DCFS_PROTOCOL_EVENTS_H_
