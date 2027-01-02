// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/dir_cache_fs.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstring>  // strerrorname_np
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_holds.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_names.h"
#include "dcfs/inline_io.h"
#include "dcfs/interruption_point.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/nfs4_acl.h"
#include "dcfs/open_files.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/sorted_keys.h"
#include "dcfs/time_convert.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "ringwork/status_macros.h"

namespace dcfs {

namespace {

// libfuse's FUSE_BACKING_STACKED_OVER (include/fuse_common.h, libfuse
// 3.18.2): a backing that is itself one layer over another.
constexpr int kBackingStackedOver = 1;

}  // namespace

DaemonLifetimes::Effects StepLifetime(DaemonLifetimes &table,
                                      DaemonLifetimes::Input input) {
  absl::StatusOr<DaemonLifetimes::Effects> stepped =
      table.Step(std::move(input));
  if (stepped.ok()) return *std::move(stepped);
  LOG(ERROR) << "lifetime table: " << stepped.status();
  return DaemonLifetimes::Effects{};
}

int InodeFlagsIn(std::string_view bytes) {
  std::array<char, sizeof(int)> raw{};
  absl::c_copy(bytes.substr(0, raw.size()), raw.begin());
  return std::bit_cast<int>(raw);
}

void NoteBestEffort(std::string_view what, const absl::Status &status) {
  if (status.ok() || absl::IsNotFound(status)) return;
  VLOG(1) << what << " failed too: " << status;
}

namespace {

// The symbolic name of `err` ("EBUSY"), for log lines.
std::string ErrnoName(int err) {
  const char *name = strerrorname_np(err);
  return name != nullptr ? name : absl::StrCat("errno ", err);
}

}  // namespace

size_t DirCacheFS::DefaultMaxHeldFds(rlim_t soft_limit) {
  constexpr rlim_t kMinReserve = 16 * 1024;
  constexpr rlim_t kMaxReserve = 64 * 1024;
  const rlim_t reserve =
      std::max(kMinReserve, std::min(kMaxReserve, soft_limit / 2));
  return soft_limit > reserve ? static_cast<size_t>(soft_limit - reserve) : 0;
}

namespace {

// Options::max_held_fds, or the default for the soft descriptor limit, and
// where it came from (for the log).
std::pair<size_t, std::string> MaxHeldFds(const DirCacheFS::Options &opts) {
  if (opts.max_held_fds.has_value()) {
    return {*opts.max_held_fds, "Options::max_held_fds"};
  }
  absl::StatusOr<struct rlimit> limit = syscalls::getrlimit(RLIMIT_NOFILE);
  if (!limit.ok()) {
    return {0, absl::StrCat("getrlimit failed: ", limit.status().ToString())};
  }
  return {DirCacheFS::DefaultMaxHeldFds(limit->rlim_cur),
          absl::StrCat("the soft RLIMIT_NOFILE of ", limit->rlim_cur)};
}

}  // namespace

absl::Status CreatedButNotCompleted(InodeId parent, std::string_view name,
                                    const absl::Status &why) {
  return absl::StatusBuilder(ProducedErrnoToStatus(
             EEXIST,
             "Could not complete a create that reached the backing "
             "filesystem (replying EEXIST, so that the kernel forgets the "
             "name's negative entry)"))
         << "for " << EscapeBytes(name) << " in directory " << parent
         << ", after " << why;
}

DirCacheFS::DirCacheFS(Context &ctx, const Options &opts, absl::Time started)
    : ctx_(ctx),
      opts_(opts),
      holds_(ctx),
      dead_connections_(ctx),
      periodic_sync_(ctx, started),
      spinups_(started),
      lookups_(MaxHeldFds(opts).first),
      removed_(ctx),
      deletes_(ctx),
      written_(MaxHeldFds(opts).first) {
  ctx_.written = &written_;
  ctx_.lookup_counts = &lookups_.Counts();
  size_t max_held_fds = written_.max_held();
  std::string source = MaxHeldFds(opts).second;
  if (max_held_fds == 0) {
    // See design.md "mmap after close" (held-fd workaround).
    LOG(WARNING) << "holding no descriptors on written files (from " << source
                 << "): the last FORGET of a file written during this run "
                    "will record its attributes unknown and durably dirty "
                    "instead of re-reading them, and the next access "
                    "re-reads them from the backing disk (raise the "
                    "descriptor limit past 16384 to hold some)";
  } else {
    LOG(INFO) << "holding at most " << max_held_fds
              << " descriptors on written files until their last FORGET "
                 "(from "
              << source << ")";
  }
}

DirCacheFS::~DirCacheFS() {
  // The descriptors the tables hold, closed in key order (EraseInOrder). A
  // Destroy that ran has emptied removed_ and pins_ already.
  removed_.EraseInOrder();  // No mark: no answer outlives a destructor.
  EraseInOrder(pins_);
  open_files_.Clear();
  if (ctx_.written == &written_) ctx_.written = nullptr;
  if (ctx_.lookup_counts == &lookups_.Counts()) ctx_.lookup_counts = nullptr;
}

absl::StatusOr<InitChoice> DirCacheFS::Init(const InitOffer &offer) {
  // dcfs makes no permission checks: the kernel makes them from the
  // attributes dcfs reports, but only under default_permissions. Without it
  // every caller could do anything the daemon (root) can. SessionLoop
  // refuses the INIT on an error.
  const std::vector<std::string> &options = opts_.mount_options;
  if (!HasDefaultPermissions(options)) {
    return FailedPreconditionErrorBuilder()
           << "The mount options (" << absl::StrJoin(options, ",") << ") lack "
           << kDefaultPermissions
           << ", which dcfs requires: the kernel would leave permission "
              "checks to dcfs, which makes none; refusing to mount";
  }

  // The backing's own stack depth, never compared with the kernel's limit:
  // one it refuses leaves passthrough off, and the EPERM of every backing
  // open reaches MakeBackingFile's backing_id 0 as ELOOP does
  // (docs/design.md, "The stack depth dcfs declares"). A depth not known
  // exactly declares at least what dcfs declared before F169.
  const StackDepth &backing = opts_.backing_stack_depth;
  auto declared = static_cast<uint32_t>(
      backing.exact ? backing.at_least
                    : std::max(backing.at_least, kBackingStackedOver));
  // A page is a few KiB, so 32 bits hold its size.
  auto page_size = static_cast<uint32_t>(syscalls::page_size());
  // The clone keeps the rule for access times that it had at the start.
  // Pinned: CloneFactsTest.ARemountsAccessTimeRuleDoesNotReachTheClone
  bool acls = HasPosixAcls(ctx_);
  ASSIGN_OR_RETURN(
      InitChoice choice,
      ChooseInit(offer, declared, page_size,
                 ctx_.atime == AtimePolicy::kNever ? SymlinkRereads::kKernel
                                                   : SymlinkRereads::kDcfs,
                 acls ? PosixAcls::kKernel : PosixAcls::kNobody,
                 // On NFS a file that dcfs still has open is not gone with its
                 // name, and a rename over it is two requests to the server.
                 ctx_.filesystem.removal_renames_held_files
                     ? CloseOrder::kKept
                     : CloseOrder::kMayBePassed));
  // ChooseInit names a stack depth exactly when it grants passthrough.
  bool passthrough = choice.limits.max_stack_depth != 0;

  // A kernel without passthrough is a missing capability with a fallback.
  // The kernel's flag names (include/uapi/linux/fuse.h).
  // Read, not pinned: nothing rests on it
  LOG(LEVEL(passthrough ? absl::LogSeverity::kInfo
                        : absl::LogSeverity::kWarning))
      << "FUSE kernel protocol " << offer.major << "." << offer.minor
      << "; FUSE_PASSTHROUGH "
      << (passthrough ? "granted" : "NOT granted (not offered)")
      << ", backing stack depth " << backing << " declared as " << declared
      << "; FUSE_POSIX_ACL "
      << (acls ? "granted" : "NOT granted (the source's mount has no ACLs)")
      << "; FUSE_DONT_MASK and FUSE_HANDLE_KILLPRIV_V2 granted"
      << "; FUSE_ATOMIC_O_TRUNC, FUSE_OVER_IO_URING and FUSE_SPLICE_READ "
         "intentionally not granted";
  return choice;
}

void DirCacheFS::Destroy(Request &request) {
  // Files still open (SIGTERM, a lazy unmount). The kernel sends no more
  // requests, and passthrough reads and writes go on without the daemon, so
  // each file a program has open keeps its attributes unknown and its
  // held_inodes row (KeepHolds), for the next start.
  // Invariant: holds_ and written_ keep every hold that is not
  // ended here until KeepHolds, below, has recorded it, so that what
  // records an attribute
  // or reinstates a row meanwhile (ForgetEveryRecord's RecordNamedRemoved)
  // sees each file still held: unknown, and with its hold's row.
  for (InodeId id : open_files_.Ids()) {
    if (open_files_.FileOf(id)->writable_refs > 0) {
      // Still open for writing, through the dead mount too: its writes end
      // here for this run (a guard event: formal/dcfs_steps.tla,
      // BeginShutdown's fm.seq), and KeepHolds below makes its written
      // hold an open's beside its mutation's row (StopKeepsF): the stop is
      // not clean (FinishRun), and the next start forgets the
      // file's attributes and capability (RecoverDirty), which the dead
      // mount's writes may change on the backing alone (DestroyWriting; no
      // phase 1 of the capability here: known_bugs/stop_clears_writer_row
      // is what the kept row protects against).
      EndWriting(AnswerMark(ctx_.answers, id), id, /*stored=*/true);
    }
  }
  // The written files the kernel still held (it sends no FORGETs at unmount):
  // each ends its hold here if nothing can store to it any more. One a
  // mapping may still store to keeps its written hold, its attributes and
  // capability unknown, and is not read; the stop is clean all the same (a
  // mapping changes nothing else dcfs records), and the next start decides
  // (StartRun; formal/dcfs_steps.tla, StopEndsHold, StopKeepsF; design.md,
  // "mmap after close").
  EndPassthrough();
  EndOpensNoProgramHas(request);
  EndHoldsNothingCanStoreTo(request);
  RetryRefusedDeletes(request);
  ForgetEveryRecord(request);
  KeepHolds();
  // holds_ stays as it is: an unmarked hold (KeepHolds tried its row again)
  // keeps FinishRun from recording the stop clean. The kernel holds no nodeid
  // now. No effects: the table holds no written file or record yet
  // (dir_cache_fs.h, lookups_).
  StepLifetime(lookups_, DaemonLifetimes::Destroyed{});
  std::vector<InodeId> generations = SortedKeys(ctx_.held_generations);
  AnswerMark of_generations(ctx_.answers, generations);
  for (InodeId id : generations) {
    ForgetHeldGeneration(ctx_, of_generations, id);
  }
  EraseInOrder(pins_);
  std::vector<InodeId> written;
  written_.ForEach([&](InodeId id, bool /*holds*/) { written.push_back(id); });
  written_.Clear(AnswerMark(ctx_.answers, written));
  LeaveHiddenNames(request);
  // The lifetime model's Destroy (formal/lifetime.tla).
  // The sets this object keeps for the running mount (holds_,
  // placeholders_, bad_time_warned_) go with it: DESTROY is the last request
  // (nothing between it and the destructor reads them: CheckDestroyed reads
  // only Bookkeeping).
  ctx_.events->Destroyed(ctx_);
}

void DirCacheFS::EndPassthrough() { open_files_.EndPassthrough(); }

void DirCacheFS::HearWriteError(Request &request, InodeId id,
                                const FileDescriptor &fd, bool last) {
  RecordWriteError(id, UnheardWriteError(ctx_, request, fd), last);
}

void DirCacheFS::RecordWriteError(InodeId id, const absl::Status &unheard,
                                  bool last) {
  if (unheard.ok()) return;
  int error = StatusToErrno(unheard);
  if (removed_.Contains(id)) {
    // (Its last open leaves nobody to tell.)
    if (!last) NoteWriteError(ctx_, id, error);
    return;
  }
  absl::Status marked = MarkSyncFailed(ctx_, id, error);
  LOG(WARNING) << "data of inode " << id << " was not written: " << unheard
               << "; its row: " << marked;
}

bool DirCacheFS::SaysNoOpenFile(InodeId id, const absl::StatusOr<bool> &none) {
  WarnUncached(ctx_, id, none.status(),
               "could not ask at the stop who has the file open, left held for "
               "the next start");
  return none.ok() && *none;
}

bool DirCacheFS::NoProgramHasOpen(Request &request, InodeId id,
                                  BackingFile &file) {
  bool writes = file.writable_refs > 0;
  if (mount_gone_) {
    if (writes) HearWriteError(request, id, file.fd, /*last=*/true);
    return true;
  }
  // The lease counts a program's open only where the kernel opened the
  // backing file for it (passthrough), and a mapping's only with no stacking
  // (EndHoldsNothingCanStoreTo).
  if (!file.passthrough_ended || opts_.backing_stack_depth != StackDepth{}) {
    return false;
  }
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd =
      ReopenFd(file.fd, O_PATH | O_CLOEXEC);
  if (!path_fd.ok()) {
    LOG(WARNING) << "Destroy: could not reopen inode " << id
                 << ", left held for the next start: " << path_fd.status();
    return false;
  }
  // A program that still writes may be told of a failure (HearWriteError) up to
  // its close. The open file that asks whether there is one is there before the
  // shared descriptor is asked, so between them they hear each: an open file
  // hears what fails after its open, whoever was told (lib/errseq.c:
  // errseq_check_and_advance, Linux v6.12, v6.18).
  BackingCall(request, "OpenToAsk");
  absl::StatusOr<FileDescriptor> reader = OpenToAsk(*path_fd);
  if (writes) HearWriteError(request, id, file.fd, /*last=*/true);
  // What else of dcfs's own counts as an open file of it: the shared
  // descriptors (the registration has ended: EndPassthrough). An OpenFile's
  // own_fd, if a declined READ made one, keeps the file held.
  file.DropWriterState();
  file.fd = HeldFd(*std::move(path_fd));
  BackingCall(request, "NoOpenFileLeft");
  if (!SaysNoOpenFile(id, reader.ok()
                              ? NoOpenFileBeside(*reader)
                              : absl::StatusOr<bool>(reader.status()))) {
    return false;
  }
  if (writes) HearWriteError(request, id, *reader, /*last=*/true);
  return true;
}

void DirCacheFS::EndOpensNoProgramHas(Request &request) {
  // (Where the answer may wait for a server, no close is made either: each
  // file stays as it is, for KeepHolds.)
  std::vector<InodeId> counted = open_files_.Ids();
  if (counted.empty() || !ctx_.filesystem.inode_answers_from_memory) return;
  size_t unowned = 0;
  for (InodeId id : counted) {
    if (ctx_.dead_held.contains(id)) continue;
    Held<BackingFile> held = open_files_.FileOf(id);
    BackingFile &file = *held;
    if (!NoProgramHasOpen(request, id, file)) continue;
    ++unowned;
    struct statx released{};
    AnswerMark mark(ctx_.answers, id);
    EndLastOpen(
        request, mark, id, file.fd, /*writes=*/file.writable_refs > 0,
        /*xattrs=*/false, /*still_last=*/[] { return true; }, released);
    // A failed one leaves the file held: KeepHolds sees to its row.
    if (holds_.Holds(id)) continue;
    HoldUntilForget(request, mark, id, file.fd);
    // Closes the shared descriptor, before the stop's statx: a writable one's
    // end gives back what xfs preallocated past the file's end.
    held.LetGo();
    open_files_.Erase(id);
  }
  open_files_.DropOpensOfNoFile();
  LOG(INFO) << "shutdown: " << unowned << " of " << counted.size()
            << " files counted as open have no program that has them open";
}

void DirCacheFS::EndHoldsNothingCanStoreTo(Request &request) {
  std::vector<InodeId> ended;
  size_t written = written_.entries();
  // Over a stacking filesystem a mapping has the file below open, not the one
  // asked about (fs/overlayfs/file.c:ovl_mmap; kernel_facts_lease_test,
  // OverAnOverlayfsAMappingIsNotCounted), nor, on 6.12, this mount
  // (ovl_open_realfile's path is overlayfs's): every file stays held. So it
  // does where the answers may wait for a server.
  // Pinned: LeaseFactsTest.OverAnOverlayfsAMappingIsNotCounted
  bool tells = opts_.backing_stack_depth == StackDepth{} &&
               ctx_.filesystem.inode_answers_from_memory;
  std::vector<InodeId> files;
  if (tells) {
    written_.ForEach([&](InodeId id, bool /*holds*/) { files.push_back(id); });
  }
  for (InodeId id : files) {
    // One still open here is held for its open (KeepHolds); one kept for a dead
    // connection, until that has gone.
    if (holds_.Holds(id) || ctx_.dead_held.contains(id)) continue;
    absl::optional_ref<const FileDescriptor> held = written_.HeldOf(id);
    if (!held.has_value()) continue;
    if (mount_gone_) {
      ended.push_back(id);
      continue;
    }
    BackingCall(request, "NoOpenFileLeft");
    if (SaysNoOpenFile(id, NoOpenFileLeft(*held))) ended.push_back(id);
  }
  absl::c_sort(ended);
  ReconcileWritten(request, ended);
  // (A failed record leaves its files in written_: ReconcileWritten.)
  LOG(INFO) << "shutdown: recorded " << written - written_.entries() << " of "
            << written
            << " files written in this run, which no program can change any "
               "more; the others stay held for the next start";
}

void DirCacheFS::KeepHolds() {
  // A hold for reading has its row by FileHolds::Reconcile's rule; one open for
  // writing has its written hold (BeginWrites), or none if a reconcile
  // ended it, and now wants an open's, which the stop's clear keeps with
  // its mutation's row (formal/dcfs_steps.tla, DestroyWriting, StopKeepsF).
  for (InodeId id : open_files_.Ids()) {
    // A writer's, at DestroyWriting's durability: durable unless its
    // mutation's row is known durable already (FSetSync).
    bool writer = open_files_.FileOf(id)->writable_refs > 0;
    AnswerMark mark(ctx_.answers, id);
    absl::Status marked = writer ? MarkHeld(ctx_, id,
                                            ctx_.dirty.durable.contains(id)
                                                ? sqlite3::Durability::kNormal
                                                : sqlite3::Durability::kSync)
                                 : holds_.Reconcile(mark, id);
    // A writer whose row could not be written keeps the stop from being
    // clean instead (as FileHolds::Reconcile's reader does; FinishRun): the
    // dead mount may write it, and its mutation's row, which only an unclean
    // stop's next start forgets, is all that tells that start so.
    if (writer && !marked.ok()) holds_.NoteUnmarked(mark, id);
    if (!marked.ok()) {
      LOG(ERROR) << "Destroy: could not record that inode " << id
                 << " stays open on the dead mount: " << marked;
    }
  }
}

void DirCacheFS::ReconcileUnmarked() {
  // (Asked here, as it is at every request's end.)
  if (holds_.AnyUnmarked()) {
    if (absl::Status failed = holds_.WriteUnmarked(); !failed.ok()) {
      NoteBestEffort("writing the row of a hold again", failed);
      return;
    }
  }
  RemakeMark();
}

void DirCacheFS::RemakeMark() {
  if (ctx_.mark == nullptr || !ctx_.mark->IsMissing()) return;
  // A dead mount's programs may still read what the start could not know of
  // (formal/known_bugs/full_cache_mark_with_dead_reader).
  if (holds_.AnyUnmarked() || dead_connections_.Tracked()) return;
  // The rows first: with the mark there, a power loss that took them would
  // leave nothing to say that they are missing.
  absl::Status made = MakeCacheDurable(ctx_);
  if (made.ok()) made = ctx_.mark->Make();
  if (!made.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "the cache cannot say yet that every open file is recorded (each "
           "request tries again): "
        << made;
    return;
  }
  LOG(INFO) << "every open file is recorded in the cache again";
}

void DirCacheFS::KeepForDeadConnections(Request &request,
                                        std::vector<DeadConnection> connections,
                                        const FileDescriptor &fusectl) {
  if (connections.empty()) {
    EndPriorHiddenNames(request);
    return;
  }
  dead_connections_.Track(std::move(connections), fusectl,
                          HasPriorHiddenNames());
}

void DirCacheFS::NoteOwnConnection(uint32_t number) {
  dead_connections_.NoteOwnConnection(number);
  if (ctx_.hidden_files.has_value()) ctx_.hidden_files->SetConnection(number);
}

void DirCacheFS::CheckDeadConnections(Request &request) {
  if (!dead_connections_.TheLastHasGone()) return;
  EndPriorHiddenNames(request);
  if (absl::Status synced = EndUnseenReads(ctx_, request); !synced.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "every file stays unknown to the cache (each request tries again): "
        << synced;
    return;
  }
  dead_connections_.LetGo(request, [this](InodeId id) {
    return holds_.Holds(id) || written_.Contains(id);
  });
}

absl::StatusOr<CachedAttr> DirCacheFS::RequireAttr(InodeId id) {
  if (IsStub(id)) {
    // A stub's row (the reads that list it need its type and number);
    // every op that would change it refuses it before getting here.
    absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx_, id);
    if (!stub.ok() && absl::IsNotFound(stub.status())) {
      return ErrnoToStatus(ESTALE, absl::StrCat("No boundary stub for nodeid ",
                                                static_cast<uint64_t>(id)));
    }
    if (!stub.ok()) return stub.status();
    return stub->attr;
  }
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
  if (!attr.ok() && absl::IsNotFound(attr.status()) && id != kRootInode) {
    // The kernel is still holding a nodeid we no longer have a row for
    // (e.g. its backing inode number was recycled and the old row
    // invalidated, or -- as with DirCacheFS::Open's second, LOOKUP_REVAL
    // retry after the first FUSE OPEN on a stale nodeid already replied
    // ESTALE and dropped the row -- a stale nodeid the kernel is about to
    // forget anyway): that is what ESTALE means to the kernel, not ENOENT.
    attr = ErrnoToStatus(ESTALE, absl::StrCat("No cached row for nodeid ", id));
  }
  return attr;
}

ReplyAttr DirCacheFS::WithStatxLogged(InodeId id, CachedAttr attr,
                                      const struct statx &stx) {
  ReplyAttr out = WithStatx(attr, stx);
  LogBadTimes(id, out);
  return out;
}

void DirCacheFS::LogBadTimes(InodeId id, const ReplyAttr &reply) {
  if (!reply.raw_times.has_value()) return;
  // Only an inode the kernel holds a lookup of is recorded: its last FORGET
  // erases the record. A reply that gives the kernel its first lookup comes
  // after this, so the first warning of an inode may be repeated once.
  if (bad_time_warned_.contains(id)) return;
  // Recorded only once logged: an inode whose warning the daemon's limit held
  // back is named at a later stat.
  if (!MayWarnUncached(ctx_)) return;
  if (lookups_.Counted(id).has_value()) bad_time_warned_.insert(id);
  LOG(WARNING) << "inode " << id
               << ": the backing reports a time that is no time (a "
                  "nanosecond field of a second or more): "
               << FormatRawTimes(*reply.raw_times)
               << "; caching nothing of it (a reply carries it as reported)";
}

void DirCacheFS::LogUncachedReply(std::string_view op,
                                  const absl::Status &status) {
  if (!IsPhase3Failure(status) || !MayWarnUncached(ctx_)) return;
  LogPhase3Failure(op, status);
}

void DirCacheFS::LogUnread(InodeId id, const absl::Status &unread) {
  if (CarriedErrno(unread) == ESTALE || !MayWarnUnread(ctx_)) return;
  LOG(WARNING) << "inode " << id
               << ": its attributes could not be read again; answered with "
                  "what dcfs had: "
               << unread;
}

absl::StatusOr<ReplyAttr> DirCacheFS::RequireAttrOrRemoved(Request &request,
                                                           InodeId id) {
  auto it = removed_.Find(id);
  if (it == removed_.end()) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
    return ReplyAttr{.attr = attr};
  }
  InlineIo io;
  co::Request<absl::StatusOr<ReplyAttr>> run(
      io, ReadRemovedAttr(request, id, it->second));
  return AnswerAtOnce(io, run);
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadRemovedAttr(
    Request &request, InodeId id, const RemovedFile &removed) {
  CO_ASSIGN_OR_RETURN(struct statx stx,
                      co_await CoStatFd(ctx_, request, *removed.fd));
  ReplyAttr reply = WithStatxLogged(id, removed.row, stx);
  reply.attr.valid = true;
  co_return reply;
}

absl::Status DirCacheFS::ReplyEntry(Request &request, FuseRequest &req,
                                    EntryReply entry) {
  RET_CHECK_NE(entry.nodeid, 0u);
  // (The directory of each request that is replied with an entry.)
  entry.entry_timeout = NameTimeoutIn(request, req.nodeid(), entry);
  if (entry.entry_timeout == absl::ZeroDuration() &&
      lookups_.Counted(static_cast<InodeId>(entry.nodeid)).has_value()) {
    request.kernel_has_name = true;
  }
  // A nodeid given its row back in this request answers from the row from
  // this reply on (its lifetime line says so).
  SettleReinstated(request);
  absl::Cleanup settle = [&] {
    SettlePlaceholder(static_cast<InodeId>(entry.nodeid));
  };
  RETURN_IF_ERROR(req.ReplyEntry(entry));
  CountLookup(static_cast<InodeId>(entry.nodeid));
  NoteLifetime(static_cast<InodeId>(entry.nodeid), LifetimeStep::kLookup);
  return absl::OkStatus();
}

absl::Status DirCacheFS::PrepareNames(
    Request &request, std::initializer_list<NameToChange> names) {
  for (const NameToChange &name : names) {
    InodeId directory = name.directory;
    // Missing row -> ESTALE; see RequireAttr().
    RETURN_IF_ERROR(RequireAttr(directory).status());
    RETURN_IF_ERROR(SettleNamesIn(ctx_, request, directory));
    if (!ctx_.hidden_files.has_value()) continue;
    HiddenFiles &hidden_files = *ctx_.hidden_files;
    for (const HiddenFiles::HiddenName &hidden :
         hidden_files.WaitingIn(directory)) {
      RemoveHiddenName(request, hidden_files, hidden);
    }
    RETURN_IF_ERROR(GiveWay(request, hidden_files, name));
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::GiveWay(Request &request, HiddenFiles &hidden_files,
                                 const NameToChange &name) {
  if (!MayBeHiddenName(name.name)) return absl::OkStatus();
  NameInDirectory made = {.directory = name.directory,
                          .name = std::string(name.name)};
  for (const HiddenFiles::HiddenName &hidden : hidden_files.Names()) {
    if (hidden.name == made) {
      return ChangeHiddenName(
          request, hidden_files, hidden,
          DiskRef<absl::Status(const Mutation &)>(
              [&](const Mutation &mutation)
                  ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                    return MoveHiddenTo(ctx_, request, mutation, hidden_files,
                                        hidden, name.directory);
                  }));
    }
  }
  return absl::OkStatus();
}

void DirCacheFS::NamesChanged(std::initializer_list<InodeId> directories) {
  if (!ctx_.hidden_files.has_value()) return;
  for (InodeId directory : directories) ctx_.hidden_files->DropTime(directory);
}

void DirCacheFS::AskForNameOfClient(InodeId directory,
                                    std::span<const InodeId> files) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  bool is_kept = hidden_files.ClientMayHaveKeptOne();
  // A name that is still to be given back moves the times of both once it is.
  const std::optional<HiddenFiles::Unreturned> &taken =
      hidden_files.unreturned();
  bool is_taken = taken.has_value() && taken->name.directory == directory;
  if (!is_kept && !is_taken) return;
  std::vector<InodeId> suspected(files.begin(), files.end());
  suspected.push_back(directory);
  AnswerMark mark(ctx_.answers, suspected);
  hidden_files.Suspect(mark, directory, files);
  // The client's name may be where a waiting reading has been already.
  ctx_.interrupted_readings.Drop(directory);
  LogIfFailed(MarkDirComplete(ctx_, directory, false),
              "having a directory listed again that may have a name of the NFS "
              "client's");
  DropKernelAttrs(std::to_array({directory}), "a removal");
  DropKernelAttrs(files, "a removal");
}

void DirCacheFS::RemoveHiddenNames(Request &request, uint64_t ino) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  for (NameInDirectory &name : hidden_files.NamesOf(ino)) {
    HiddenFiles::HiddenName hidden = {.ino = ino, .name = std::move(name)};
    if (!hidden_files.IsPrior(hidden)) {
      RemoveHiddenName(request, hidden_files, hidden);
    }
  }
}

void DirCacheFS::RemoveHiddenName(Request &request, HiddenFiles &hidden_files,
                                  const HiddenFiles::HiddenName &hidden) {
  absl::Status removed = TryRemoveHiddenName(request, hidden_files, hidden);
  if (removed.ok()) return;
  hidden_files.Wait(hidden.ino, hidden.name);
  LOG(WARNING) << "could not remove " << EscapeBytes(hidden.name.name)
               << " in directory " << hidden.name.directory
               << ", which keeps a removed file: " << removed;
}

absl::Status DirCacheFS::TryRemoveHiddenName(
    Request &request, HiddenFiles &hidden_files,
    const HiddenFiles::HiddenName &hidden) {
  return ChangeHiddenName(
      request, hidden_files, hidden,
      DiskRef<absl::Status(const Mutation &)>(
          [&](const Mutation &mutation)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                return RemoveHiddenAt(ctx_, request, mutation, hidden_files,
                                      hidden.ino, hidden.name);
              }));
}

absl::Status DirCacheFS::ChangeHiddenName(
    Request &request, HiddenFiles &hidden_files,
    const HiddenFiles::HiddenName &hidden,
    DiskRef<absl::Status(const Mutation &)> change) {
  // It may be the only name of a file that is to have its own back.
  RETURN_IF_ERROR(SettleTakenName(ctx_, request, hidden_files));
  InodeId directory = hidden.name.directory;
  ASSIGN_OR_RETURN(CachedAttr before, GetAttr(ctx_, directory));
  InodeId directories[] = {directory};
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginHiddenNameChange(ctx_, directories, hidden.ino));
  hidden_files.BeginChange();
  absl::Cleanup end = [&] {
    hidden_files.EndChange();
    mutation.End();
  };
  // Before the server is asked: a program of a dead mount hears of no later
  // change.
  DropKernelAttrs(mutation.Ids(), "the change of a hidden name");
  RETURN_IF_ERROR(KeepTimeOf(ctx_, request, hidden_files, directory, before));
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::Status changed = change(mutation);
  AskForNameOfClient(directory, mutation.Ids());
  MutationReturned(mutation, changed, /*journaled=*/true);
  return changed;
}

absl::Status DirCacheFS::CacheFailure() const {
  return ctx_.db.StorageFailure();
}

bool DirCacheFS::HasPriorHiddenNames() const {
  return ctx_.hidden_files.has_value() && ctx_.hidden_files->HasPrior();
}

void DirCacheFS::EndPriorHiddenNames(Request &request) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  for (const HiddenFiles::HiddenName &hidden : hidden_files.EndPrior()) {
    absl::StatusOr<bool> shown = HasShownName(ctx_, request, hidden);
    // One that cannot be asked of waits too.
    LogIfFailed(shown.status(), "asking for the names of a removed file");
    if (shown.value_or(true)) {
      hidden_files.Wait(hidden.ino, hidden.name);
    } else {
      RemoveHiddenName(request, hidden_files, hidden);
    }
  }
}

void DirCacheFS::LeaveHiddenNames(Request &request) {
  if (!ctx_.hidden_files.has_value()) return;
  HiddenFiles &hidden_files = *ctx_.hidden_files;
  if (mount_gone_) {
    // What dcfs itself has open the client would give a name of its own. A
    // delete that was refused, or a removal that nobody could read, may have a
    // descriptor yet, until dcfs has ended (row F3214).
    open_files_.Clear();
    for (const HiddenFiles::HiddenName &hidden : hidden_files.Names()) {
      if (!hidden_files.IsPrior(hidden)) {
        RemoveHiddenName(request, hidden_files, hidden);
      }
    }
  }
  for (InodeId directory : hidden_files.DirectoriesWithTimes()) {
    NoteBestEffort("giving a directory its modification time back at the stop",
                   StatNode(ctx_, request, directory).status());
  }
  if (!hidden_files.Names().empty()) return;
  LogIfFailed(hidden_files.ForgetDirectories(),
              "forgetting the notes of hidden names");
}

absl::Status DirCacheFS::RetireRemoved(Request &request, InodeId id,
                                       HeldFd &held) {
  RET_CHECK(!HasOpenFiles(id))
      << "retiring inode " << id << " with an open file";
  Removal removal{.id = id};
  // Over the removal of its hidden names too (RetiredInMemory): the sets are
  // then as they stay.
  AnswerMark mark(ctx_.answers, id);
  RETURN_IF_ERROR(DeleteRemovedRow(id, removal));
  RetiredInMemory(mark, request, id, removal.retired_row, std::move(held));
  return absl::OkStatus();
}

absl::Status DirCacheFS::DeleteRemovedRow(InodeId id, Removal &removal) {
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  if (!row.ok() && !absl::IsNotFound(row.status())) return row.status();
  // Model: for a stale handle, the identity model's stale reopen, which
  // makes the row go next (formal/IdentTrace.tla's T_IdResolve), as OpenNode
  // sends it right before ForgetStale: only once the delete has happened
  // (it may be refused alone, a step of phase 3, and the row then stays),
  // and before the "gone" line its InodeForgotten writes.
  auto stale_resolve = [&] {
    if (!removal.stale || !row.ok()) return;
    ctx_.events->IdentityResolved(
        ctx_, id,
        {.outcome = IdentityCheck::Outcome::kStaleHandle,
         .row_ino = row->backing_ino,
         .row_gen = row->backing_gen,
         .row_btime_known = row->btime.has_value(),
         .row_btime_sec = BtimeOrZero(*row).tv_sec,
         .row_btime_nsec = BtimeOrZero(*row).tv_nsec});
  };
  // Already gone is fine, as in ForgetRemoved: nothing else can be relying
  // on the row.
  if (absl::Status deleted = DeleteInode(ctx_, id, stale_resolve);
      !deleted.ok() && !absl::IsNotFound(deleted)) {
    return deleted;
  }
  removal.retired = true;
  if (row.ok()) removal.retired_row = *std::move(row);
  return absl::OkStatus();
}

void DirCacheFS::RetiredInMemory(const AnswerMark &mark, Request &request,
                                 InodeId id,
                                 const std::optional<CachedAttr> &row,
                                 HeldFd held) {
  // An unnamed file that was never linked goes this way too.
  tmpfiles_.erase(id);
  // The delete that was refused has worked: a retry would delete the row that
  // a link may give the file back.
  deletes_.Drop(id);
  // Its held descriptor would keep the unlinked file's space allocated
  // (design.md "mmap after close"); the removed record, if any, holds one.
  written_.Take(mark, id);
  // A row that was already gone (invalidated meanwhile) leaves nothing to
  // answer from.
  if (!row.has_value()) return;
  if (held != nullptr && lookups_.Counted(id).has_value()) {
    removed_.Keep(mark, id, RemovedFile{.row = *row, .fd = std::move(held)});
    return;
  }
  NoteHeldGeneration(ctx_, mark, id, row->fuse_gen);
  // The NFS client gives a file that is open a name of its own instead of
  // removing it.
  held = HeldFd();
  RemoveHiddenNames(request, row->backing_ino);
}

void DirCacheFS::ReadAttrs(Request &request, InodeId id,
                           absl::optional_ref<const FileDescriptor> fd,
                           std::string_view op, std::vector<AttrsRead> &reads) {
  absl::StatusOr<struct statx> stx = ReadPhase3Attrs(ctx_, request, id, fd);
  if (!stx.ok()) {
    LogPhase3Failure(op, stx.status());
    return;
  }
  reads.push_back({.id = id, .stx = *stx});
}

absl::Status DirCacheFS::RecordAttrs(const Mutation &mutation,
                                     std::span<const AttrsRead> reads,
                                     std::string_view op) {
  for (const AttrsRead &read : reads) {
    RETURN_IF_ERROR(Phase3Step(ctx_, op, [&] {
      return RecordPhase3Attrs(ctx_, mutation, read.id, read.stx);
    }));
  }
  return absl::OkStatus();
}

void DirCacheFS::RetryRefusedDeletes(Request &request) {
  deletes_.Retry(
      request, [this](InodeId id) { return HasOpenFiles(id); },
      PendingDeletes::Retire(
          [this, &request](InodeId id, HeldFd &held)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                return RetireRemoved(request, id, held);
              }));
}

namespace {

// Whether a LOOKUP answers from what dcfs knows though the attributes could not
// be read, for `unread`: not where the object is gone (ESTALE, unless it only
// may be: a placeholder's parent whose rename the cache could not record), nor
// for the two errors at which the kernel keeps the name (fs/fuse/dir.c:
// fuse_dentry_revalidate).
// Pinned: FuseRevalidateFactsTest.AFailedLookupDetachesWhatIsMountedOnTheName
bool AnswersThoughUnread(const absl::Status &unread) {
  int err = StatusToErrno(unread);
  if (err == ESTALE) return MayBeGone(unread);
  return err != EINTR && err != ENOMEM;
}

}  // namespace

absl::StatusOr<EntryReply> DirCacheFS::StubEntry(Request &request, InodeId id) {
  absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx_, id);
  if (!stub.ok() && absl::IsNotFound(stub.status())) {
    // A listing found it gone: its pin, which would still answer
    // (kernel_facts_btrfs_subvol_test's B7), goes with it
    // (formal/subvol_pins.tla, UnlistedNotServed).
    pins_.erase(id);
    placeholders_.erase(id);
    return ErrnoToStatus(ESTALE, absl::StrCat("No boundary stub for nodeid ",
                                              static_cast<uint64_t>(id)));
  }
  RETURN_IF_ERROR(stub.status());
  // A snapshot's placeholder is no subvolume, and its handle never reopens
  // (kernel_facts_btrfs_subvol_test's B9), so nothing pins it.
  ReplyAttr reply;
  if (IsMadePlaceholder(id)) {
    ASSIGN_OR_RETURN(reply, PlaceholderAttr(request, *stub));
  } else if (IsPlaceholderStub(id)) {
    // An automount point, or a case-insensitive or encrypted directory: as its
    // directory's listing read it. To ask again is a request to the server,
    // which may be away, or a read of the disk, for a directory that is there
    // to be mounted over. A change of it shows at the next listing. Its owner
    // is of SOURCE's id mapping, and is read again if that changes
    // (cache::ForgetEveryOwner).
    reply = ReplyAttr{.attr = stub->attr};
    reply.attr.valid = true;
  } else {
    ASSIGN_OR_RETURN(struct statx root, PinnedRootStat(request, *stub));
    // A root time that is no time is replied as the row's, as the probe
    // that recorded the row keeps it (russ, 2026-12-01, option (a) of row
    // F1357; SetRefused).
    reply = WithStatxLogged(id, stub->attr, root);
    reply.raw_times.reset();
    // Its row keeps no access time of dcfs's (kSqlPutSubvolume), which never
    // lists it.
    if (std::optional<StatxTimeSet> times = StatxTimes(root)) {
      reply.attr.times = times;
    }
  }
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = stub->attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = kKernelCacheTimeout;
  entry.entry_timeout = kKernelCacheTimeout;
  // Writes inside a subvolume never reach dcfs: the kernel asks again at
  // each stat, which the pin answers from memory (formal/subvol_pins.tla,
  // AttrsLive).
  if (IsSubvolumeStub(id)) entry.attr_timeout = absl::ZeroDuration();
  // Each walk of a made placeholder's name looks it up again (fs/fuse/dir.c:
  // fuse_dentry_revalidate), which makes a new one (PlaceholderAttr).
  // Pinned: FuseTimeoutFactsTest.AZeroEntryTimeoutAsksOnEveryWalk
  if (IsMadePlaceholder(id)) {
    entry.attr_timeout = absl::ZeroDuration();
    entry.entry_timeout = absl::ZeroDuration();
  }
  return entry;
}

bool DirCacheFS::IsMadePlaceholder(InodeId id) const {
  return IsPlaceholderStub(id) &&
         ctx_.filesystem.empty_subvolume_dir_ino.has_value();
}

absl::StatusOr<ReplyAttr> DirCacheFS::PlaceholderAttr(
    Request &request, const SubvolumeRow &stub) {
  bool remake = request.remaking_placeholder == stub.id;
  if (auto it = placeholders_.find(stub.id);
      !remake && it != placeholders_.end() && it->second.attr.valid) {
    return it->second;
  }
  // The parent is no stub: a stub refuses everything inside it.
  ASSIGN_OR_RETURN(CachedAttr parent_row, RequireAttr(stub.parent));
  absl::StatusOr<EntryReply> parent =
      EntryForAttr(request, stub.parent, parent_row, std::nullopt);
  absl::StatusOr<absl::Time> now = ctx_.now().ToStatusOr();
  const absl::Status &made = parent.ok() ? now.status() : parent.status();
  // Looked up after the parent was asked: nothing that points into the table
  // is held across a call of the backing.
  auto held = placeholders_.find(stub.id);
  // An error would have the kernel detach what is mounted on the one it holds
  // (EntryOfKnownDirectory).
  if (!made.ok() && held != placeholders_.end() && AnswersThoughUnread(made)) {
    LogUnread(stub.parent, made);
    return held->second;
  }
  RETURN_IF_ERROR(made);
  if (!remake && held != placeholders_.end()) {
    CachedAttr &kept = held->second.attr;
    kept.st.st_uid = parent->attr.st_uid;
    kept.st.st_gid = parent->attr.st_gid;
    kept.valid = true;
    return held->second;
  }
  // The row keeps the placeholder's nodeid (st_ino) and generation.
  ReplyAttr reply{.attr = stub.attr};
  CachedAttr &attr = reply.attr;
  attr.valid = true;
  // S_IFDIR | S_IRUGO | S_IWUSR | S_IXUGO (fs/btrfs/inode.c:new_simple_dir).
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_mode = S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH | S_IWUSR | S_IXUSR |
                    S_IXGRP | S_IXOTH;
  // fs/inode.c:inode_init_always_gfp, Linux v6.18.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_nlink = 1;
  attr.st.st_rdev = 0;
  attr.st.st_size = 0;
  attr.st.st_blocks = 0;
  // The superblock's block size (fs/stat.c:generic_fillattr), as the
  // parent's.
  // Pinned: SubvolFactsTest.APlaceholderIsMadeAnewAtEachInstantiation
  attr.st.st_blksize = parent->attr.st_blksize;
  attr.st.st_uid = parent->attr.st_uid;
  attr.st.st_gid = parent->attr.st_gid;
  attr.btime.reset();
  // btrfs copies the parent's atime field as it is, one that is no time
  // too: then the reply carries the three times as they are.
  if (absl::StatusOr<absl::Time> atime = FromTimespec(parent->attr.st_atim);
      atime.ok()) {
    attr.times = StatxTimeSet{.atime = *atime, .mtime = *now, .ctime = *now};
  } else {
    reply.raw_times = RawTimes{.atime = parent->attr.st_atim,
                               .mtime = absl::ToTimespec(*now),
                               .ctime = absl::ToTimespec(*now)};
  }
  if (remake) {
    request.remade_placeholder = reply;
  } else {
    placeholders_.emplace(stub.id, reply);
  }
  return reply;
}

absl::StatusOr<struct statx> DirCacheFS::PinnedRootStat(
    Request &request, const SubvolumeRow &stub) {
  if (auto pin = pins_.find(stub.id); pin != pins_.end()) {
    // A deleted subvolume's pin would still answer (B7 of
    // kernel_facts_btrfs_subvol_test; formal/subvol_pins.tla,
    // DeadNotServed).
    absl::Status live = CheckPinLive(ctx_, request, stub, pin->second.handle);
    if (CarriedErrno(live) == ESTALE) pins_.erase(pin);
    RETURN_IF_ERROR(live);
    BackingCall(request, kPinnedRootCall);
    return StatFd(ctx_, request, pin->second.fd);
  }
  ASSIGN_OR_RETURN(PinnedRoot pinned, PinBoundary(ctx_, request, stub));
  // A mountpoint's is held no longer than this (formal/subvol_pins.tla,
  // MountpointsNeverPinned).
  if (ctx_.mountpoints.Covers(stub.id)) return pinned.stx;
  pins_.emplace(stub.id, Pin{.fd = std::move(pinned.fd),
                             .handle = std::move(pinned.handle)});
  return pinned.stx;
}

void DirCacheFS::SweepPins(Request &request) {
  if (pins_.empty()) return;
  // One point read: no row went since the last sweep, so no pin lost its.
  absl::StatusOr<int64_t> dropped = GetSubvolumeRowsDropped(ctx_);
  if (!dropped.ok()) {
    LOG(WARNING) << "could not read the dropped subvolume rows to sweep the "
                    "pins, which stay: "
                 << dropped.status();
    return;
  }
  if (*dropped == rows_dropped_at_sweep_) return;
  bool all_checked = true;
  for (InodeId id : SortedKeys(pins_)) {
    auto pin = pins_.find(id);
    if (absl::StatusOr<SubvolumeRow> row = GetSubvolume(ctx_, id);
        row.ok() || !absl::IsNotFound(row.status())) {
      all_checked = all_checked && row.ok();  // unreadable: ask again
      continue;
    }
    absl::StatusOr<bool> gone = PinGone(ctx_, request, pin->second.handle);
    if (!gone.ok()) {
      LOG(WARNING) << "could not check the pin of subvolume nodeid "
                   << static_cast<uint64_t>(id)
                   << " with no row: " << gone.status();
      all_checked = false;
      continue;
    }
    // A live subvolume's pin without a row stays, and is asked about again
    // at the next sweep: the subvolume may be deleted meanwhile.
    if (*gone) {
      pins_.erase(pin);
    } else {
      all_checked = false;
    }
  }
  if (all_checked) rows_dropped_at_sweep_ = *dropped;
}

bool DirCacheFS::RunDueSyncPoint(Request &request) {
  ClockReading now = ctx_.now();
  spinups_.Begins(now);
  // The pins are swept at each sync point, which comes with a request
  // (formal/subvol_pins.tla, Sweep).
  bool more = periodic_sync_.RunDueSyncPoint(
      request, now,
      DiskRef<void()>([this, &request]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                          kMayWaitForDisk) { SweepPins(request); }));
  if (now.ok()) {
    spinups_.Worked(ctx_.backing_calls.load(std::memory_order_relaxed), now);
  }
  return more;
}

absl::Status DirCacheFS::SyncNow(Request &request) {
  return periodic_sync_.SyncNow(request);
}

void DirCacheFS::SettlePlaceholder(InodeId id) {
  if (lookups_.Counted(id).has_value()) return;
  placeholders_.erase(id);
}

bool DirCacheFS::MeansAnotherObject(const ProtocolRequest &request) const {
  if (ctx_.held_generations.empty()) return false;
  if (request.op == Op::kLookup && request.name == ".") return false;
  return absl::c_any_of(std::array{request.ino, request.newparent},
                        [&](Ino id) {
                          auto held = ctx_.held_generations.find(id);
                          if (held == ctx_.held_generations.end()) return false;
                          // One with no row, or that cannot be read, gets its
                          // error as ever.
                          absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
                          return row.ok() && row->fuse_gen != held->second;
                        });
}

bool DirCacheFS::KernelHolds(const EntryReply &entry) const {
  auto id = static_cast<InodeId>(entry.nodeid);
  if (!lookups_.Counted(id).has_value()) return false;
  auto held = ctx_.held_generations.find(id);
  return held == ctx_.held_generations.end() ||
         held->second == entry.generation;
}

void DirCacheFS::CountLookup(InodeId id) {
  StepLifetime(lookups_, DaemonLifetimes::EntryReplied{.id = id});
  DropHeldGeneration(id);
}

void DirCacheFS::DropHeldGeneration(InodeId id) {
  if (!ctx_.held_generations.contains(id)) return;
  ForgetHeldGeneration(ctx_, AnswerMark(ctx_.answers, id), id);
}

std::optional<std::string> DirCacheFS::MountpointOf(
    const ProtocolRequest &request) const {
  const MountpointNames &mountpoints = ctx_.mountpoints;
  if (mountpoints.names.empty()) return std::nullopt;
  for (Ino id : {request.ino, request.newparent}) {
    if (auto it = mountpoints.ids.find(id); it != mountpoints.ids.end()) {
      return it->second.name;
    }
  }
  // The name itself, but its LOOKUP (served as any name's, EntryFor
  // answering): removed, renamed, or made again.
  if (request.ino == kRootInode && request.op != Op::kLookup &&
      mountpoints.names.contains(request.name)) {
    return std::string(request.name);
  }
  if (request.newparent == kRootInode &&
      mountpoints.names.contains(request.newname)) {
    return std::string(request.newname);
  }
  return std::nullopt;
}

absl::Status DirCacheFS::FollowOverflowIdsOfIdmappedSource() {
  absl::StatusOr<OverflowIds> now = opts_.proc_dir.ReadOverflowIds();
  if (!now.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "Could not read which ids a stat shows for an owner that SOURCE's "
           "mount does not map, taking them as they were: "
        << now.status();
    return absl::OkStatus();
  }
  if (*now == ctx_.overflow_ids) return absl::OkStatus();
  AllAnswerMark mark(ctx_.answers);
  RETURN_IF_ERROR(ChangeOverflowIds(ctx_, mark, *now))
      << "forgetting the owners read before kernel.overflowuid or "
         "kernel.overflowgid changed";
  for (InodeId id : SortedKeys(placeholders_)) {
    placeholders_.at(id).attr.valid = false;
  }
  return absl::OkStatus();
}

namespace {

// What a mountpoint shows of `st`, its directory's: whom it lets in, and its
// number. The rest is an empty directory's, whatever is in it (russ,
// 2026-12-18: "Empty dir, refuse changes"): two links, and its times the epoch,
// so that nobody takes them for the backing's.
// `Stat` is struct stat or a row's StatFields.
template <typename Stat>
Stat AsAnEmptyDirectory(const Stat &st) {
  Stat empty = {};
  empty.st_ino = st.st_ino;
  empty.st_mode = st.st_mode;
  empty.st_uid = st.st_uid;
  empty.st_gid = st.st_gid;
  empty.st_nlink = 2;
  return empty;
}

}  // namespace

absl::StatusOr<EntryReply> DirCacheFS::MountpointEntry(Request &request,
                                                       InodeId id) {
  // Whom it lets in is the kernel's to check, by what the backing has
  // (default_permissions): of what is below it a program or a handle reaches
  // what it would on the backing.
  // Pinned: SearchedFuseHandlesTest.TheServersModeAndAclDecideWhoSearches
  // Pinned: NfsFactsTest.ADirectoryIsSearchedAsWhoSendsTheHandleOfWhatIsInIt
  EntryReply entry{};
  if (IsStub(id)) {
    ASSIGN_OR_RETURN(entry, StubEntry(request, id));
  } else {
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    ASSIGN_OR_RETURN(entry, EntryForAttr(request, id, row));
  }
  entry.attr = AsAnEmptyDirectory(entry.attr);
  entry.attr_timeout = absl::ZeroDuration();
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::Status DirCacheFS::LookupInMountpoint(Request &state, FuseRequest &req,
                                            InodeId id, std::string_view name) {
  // Inside an empty directory: its "." and "..", nothing else.
  if (name == ".") {
    ASSIGN_OR_RETURN(EntryReply entry, MountpointEntry(state, id));
    return ReplyEntry(state, req, entry);
  }
  if (name == "..") {
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(state, kRootInode));
    return ReplyEntry(state, req, entry);
  }
  // (Nothing below a stub is ever found.)
  if (!IsStub(id)) {
    ASSIGN_OR_RETURN(bool refused, RefusesTheWalk(state, req, id, name));
    if (refused) return absl::OkStatus();
  }
  if (name.size() > ctx_.name_max) return req.ReplyErrno(ENAMETOOLONG);
  // A child that the kernel holds, by the name it found it at. (If the name
  // leads to another object now, that one was not opened by handle.)
  if (std::optional<Ino> held = walks_.ChildAt(static_cast<Ino>(id), name);
      held.has_value()) {
    ASSIGN_OR_RETURN(EntryReply entry, EntryBelow(state, id, name));
    // (An Ino, as a subvolume's nodeid is negative there.)
    if (held == static_cast<Ino>(entry.nodeid) && KernelHolds(entry)) {
      return ReplyEntry(state, req, entry);
    }
  }
  return req.ReplyErrno(ENOENT);
}

absl::Status DirCacheFS::ServeMountpoint(Request &state, FuseRequest &req,
                                         const ProtocolRequest &request,
                                         std::string_view name,
                                         DiskRef<absl::Status()> handler) {
  // INFO, once per name per run (russ, 2026-12-18: "INFO, once per name per
  // run"): systemd's check that a mount point is empty, before it mounts
  // the bind, reaches dcfs at every boot, so the line says what is known,
  // not that the mount is missing.
  if (mountpoints_logged_.FirstTime(std::string(name))) {
    LOG(INFO) << "a request (" << request << ") reached mountpoint "
              << EscapeBytes(name)
              << " before anything was mounted over it; served an empty "
                 "directory, changes refused (systemd checks a mount point "
                 "this way before mounting over it; see dcfs(8), \"Binding "
                 "a raw directory over its name\"); later requests on it are "
                 "not logged";
  }
  InodeId id = static_cast<InodeId>(request.ino);
  switch (request.op) {
    // Their handlers answer a mountpoint themselves (an empty listing), or as
    // any directory that changes with no request (its xattrs, its ACL among
    // them, which the kernel checks), or read nothing of it (STATFS: its
    // filesystem's). ACCESS is denied as everywhere, and logged: none comes,
    // since Init() refuses a mount without default_permissions.
    case Op::kAccess:
    case Op::kOpendir:
    case Op::kReaddir:
    case Op::kReaddirplus:
    case Op::kReleasedir:
    case Op::kRelease:
    case Op::kGetxattr:
    case Op::kListxattr:
    case Op::kStatfs:
      return handler();
    case Op::kLookup:
      return LookupInMountpoint(state, req, id, request.name);
    case Op::kGetattr: {
      ASSIGN_OR_RETURN(EntryReply entry, MountpointEntry(state, id));
      return req.ReplyAttr(entry.attr, entry.attr_timeout);
    }
    case Op::kReadlink:
      return req.ReplyErrno(EINVAL);
    case Op::kIoctl:
      return req.ReplyErrno(ENOTTY);
    case Op::kFsyncdir:
    case Op::kFsync:
    case Op::kFlush:
      return req.ReplyErrno(0);
    // A regular file's requests: none comes for a mountpoint, a directory.
    case Op::kOpen:
    case Op::kRead:
    case Op::kLseek:
    // The changes at or below it (russ, 2026-12-18: "Empty dir, refuse
    // changes"). EROFS: it cannot be changed here, which no permission
    // would allow either; EACCES would send the caller after its
    // permissions.
    case Op::kSetattr:
    case Op::kMknod:
    case Op::kMkdir:
    case Op::kUnlink:
    case Op::kRmdir:
    case Op::kSymlink:
    case Op::kRename:
    case Op::kLink:
    case Op::kLinkTmpfile:
    case Op::kWrite:
    case Op::kSetxattr:
    case Op::kRemovexattr:
    case Op::kCreate:
    case Op::kFallocate:
    case Op::kCopyFileRange:
    case Op::kTmpfile:
    // Never a request here: a FORGET has no reply and is not served through
    // this, and the others are no operation. Refused, as before each had a
    // name.
    case Op::kForget:
    case Op::kBatchForget:
    case Op::kOther:
    case Op::kCount:
      return req.ReplyErrno(EROFS);
  }
}

absl::Status DirCacheFS::RefuseStub(FuseRequest &req, InodeId id,
                                    std::string_view op, int err) {
  // A stub whose row is gone (its dentry relisted, or recovered) is a stale
  // nodeid like any other: ESTALE makes the kernel's path walk look the
  // name up again (LOOKUP_REVAL) and find what it is now (review L3).
  absl::StatusOr<SubvolumeRow> current = GetSubvolume(ctx_, id);
  if (!current.ok() && absl::IsNotFound(current.status())) {
    pins_.erase(id);  // as StubEntry's
    placeholders_.erase(id);
    return req.ReplyErrno(ESTALE);
  }
  if (stubs_logged_.FirstTime(id)) {
    const absl::StatusOr<SubvolumeRow> &stub = current;
    LOG(ERROR) << "refusing " << op << " on or inside the boundary stub "
               << (stub.ok() ? EscapeBytes(stub->name) : "(unreadable)")
               << " (nodeid " << static_cast<uint64_t>(id) << ", in directory "
               << (stub.ok() ? stub->parent : 0) << ") with " << ErrnoName(err)
               << ": a subvolume, a share the NFS client would mount there, or "
                  "a case-insensitive or encrypted directory, none of which "
                  "dcfs serves: mount it over the stub (see dcfs(8)); logged "
                  "once per stub";
  }
  return req.ReplyErrno(err);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryFor(
    Request &request, InodeId id,
    std::optional<InterruptionPoint> interruption_point) {
  if (ctx_.mountpoints.Covers(id)) return MountpointEntry(request, id);
  if (IsStub(id)) return StubEntry(request, id);
  ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(id));
  return EntryForAttr(request, id, attr, interruption_point);
}

absl::StatusOr<std::string> DirCacheFS::AclOf(Request &request, InodeId id) {
  if (auto it = removed_.Find(id); it != removed_.end()) {
    BackingCall(request, "ReadAclFd");
    return ReadAclFd(*it->second.fd);
  }
  absl::StatusOr<std::optional<std::string>> known =
      GetXattr(ctx_, id, kAclAccessXattr);
  if (known.ok() && known->has_value()) return *std::move(*known);
  // No row is one that was not asked for yet (XattrsOf in backing.cc).
  if (!known.ok() && !absl::IsNotFound(known.status())) return known.status();
  BackingCall(request, "RefreshXattr");
  HeldFd open = OpenFdOf(id);
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<std::string>>> run(
      io, RefreshXattr(ctx_, request, id, kAclAccessXattr, open));
  ASSIGN_OR_RETURN(std::optional<std::string> read, AnswerAtOnce(io, run));
  return std::move(read).value_or("");
}

absl::StatusOr<Credentials> DirCacheFS::CallerTheKernelJudged(
    const FuseRequest &req) const {
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  // (Root's are empty: Credentials.)
  if (caller.groups_unknown && caller.uid != 0 &&
      !ctx_.filesystem.checks_the_requester) {
    caller.capabilities.Add(CAP_DAC_OVERRIDE);
  }
  return caller;
}

absl::Status DirCacheFS::AskAsCaller(Request &request, FuseRequest &req,
                                     InodeId id, int mode) {
  // (Root is the server's too: ServerSurelyLetsRead's precondition.)
  if (!ctx_.filesystem.checks_the_requester || req.caller_uid() == 0) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));
  if (auto it = removed_.Find(id); it != removed_.end()) {
    BackingCall(request, "AccessFdAs");
    return AccessFdAs(caller, *it->second.fd, mode);
  }
  // ESTALE of an object that has no row any more, not what the question says.
  RETURN_IF_ERROR(RequireAttr(id).status());
  return AccessAs(ctx_, request, caller, id, mode, OpenFdOf(id));
}

bool DirCacheFS::KernelSearchesRightly(Request &request, InodeId dir) {
  if (!ctx_.filesystem.checks_the_requester) return true;
  absl::StatusOr<CachedAttr> attr = RequireAttr(dir);
  if (!attr.ok() || !attr->valid) return false;
  absl::StatusOr<std::string> acl = "";
  if (ctx_.filesystem.nfs4_acls) acl = AclOf(request, dir);
  return acl.ok() && KernelSearchesAsServer(attr->st.st_uid, attr->st.st_gid,
                                            attr->st.st_mode, *acl);
}

absl::Status DirCacheFS::AskToRead(Request &request, FuseRequest &req,
                                   InodeId id, const CachedAttr &attr) {
  if (!ctx_.filesystem.checks_the_requester || req.caller_uid() == 0) {
    return absl::OkStatus();
  }
  auto is_sure_with = [&](std::string_view acl) {
    return ServerSurelyLetsRead(req.caller_uid(), attr.st.st_uid,
                                attr.st.st_mode, acl);
  };
  // The ACL is read only if it may settle the question, and once read is known.
  // (Attributes that are marked unknown may be older than a chown.)
  if (attr.valid && is_sure_with("")) {
    absl::StatusOr<std::string> acl = AclOf(request, id);
    if (acl.ok() && is_sure_with(*acl)) return absl::OkStatus();
  }
  return AskAsCaller(request, req, id, R_OK);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryForAttr(
    Request &request, InodeId id, CachedAttr attr,
    std::optional<InterruptionPoint> interruption_point) {
  ASSIGN_OR_RETURN(
      ReplyAttr reply,
      FreshAttr(request, id, ReplyAttr{.attr = attr}, interruption_point));

  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = ReplyTimeoutFor(request, id, reply);
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::Duration DirCacheFS::ReplyTimeoutFor(Request &request, InodeId id,
                                           const ReplyAttr &reply) const {
  // A reply that carries times as the backing reported them, uncached, is
  // asked for again.
  if (reply.raw_times.has_value()) return absl::ZeroDuration();
  if (OwnerMayShowOtherwise(request, reply.attr)) return absl::ZeroDuration();
  // Whether the row records the attributes (a record can fail, or a mutation
  // overlap the read: CanFill) changes nothing here. They are what the
  // backing said at this reply, and the kernel's copy stays right until the
  // object changes: a change dcfs makes drops that copy after its phase 3,
  // recorded or not (DropKernelAttrs), and what changes with no request is
  // known from memory, not from the row (AttrTimeoutFor).
  return AttrTimeoutFor(id, reply.attr.st.st_mode);
}

bool DirCacheFS::OwnerMayShowOtherwise(Request &request,
                                       const CachedAttr &attr) const {
  // One that is mapped to the same id costs the same requests, and is answered
  // as rightly.
  if (!ctx_.mounts.source_is_idmapped()) return false;
  if (ctx_.overflow_ids.MayBeOf(attr.st.st_uid, attr.st.st_gid)) return true;
  // From the rows alone, which were read when the settings were those.
  if (request.first_backing_call.empty()) return false;
  // Read during this request, before or after a change of them in it.
  absl::StatusOr<OverflowIds> now = opts_.proc_dir.ReadOverflowIds();
  return !now.ok() || now->MayBeOf(attr.st.st_uid, attr.st.st_gid);
}

bool DirCacheFS::KernelMayWrite(InodeId id) const {
  // Kept for a dead connection: its dead mount's holders may write it
  // through a passthrough open or a mapping at any moment, with no request
  // (formal/dcfs_steps.tla, DeadWrite), as a written file's mapping may.
  return holds_.IsWriting(id) || written_.Contains(id) ||
         ctx_.dead_held.contains(id);
}

bool DirCacheFS::IsWrittenFile(InodeId id) const {
  // Context::written and Context::removed are written_ and removed_'s
  // identities (they point it there).
  return MayBePunched(ctx_, id);
}

absl::optional_ref<const FileDescriptor> DirCacheFS::UnseenFdOf(
    InodeId id, const HeldFd &open) const {
  // Held: its opens' descriptor (unknown on read), whether or not it is
  // written.
  if (open != nullptr) return *open;
  return written_.HeldOf(id);
}

bool DirCacheFS::IsKnownOutside(InodeId id) const {
  if (!ctx_.MayLackSide()) return true;
  absl::StatusOr<bool> known = KnownOutside(ctx_, id);
  return known.ok() && *known;
}

absl::Duration DirCacheFS::NameTimeoutIn(Request &request, InodeId dir,
                                         const EntryReply &entry) {
  return NameTimeoutIn(dir, entry, KernelSearchesRightly(request, dir));
}

absl::Duration DirCacheFS::NameTimeoutIn(InodeId dir, const EntryReply &entry,
                                         bool searched_rightly) const {
  if (!searched_rightly || IsNeverRecorded(ctx_, dir)) {
    return absl::ZeroDuration();
  }
  // A directory's name outside goes nowhere else; any other's a RENAME may
  // take below, with its timeout (fs/dcache.c:d_move), and its reply has none
  // to change that (formal/names_below.tla, KeptNamesTrue).
  // Pinned: FuseHandlesTest.ARenamedNameKeepsItsTimeout
  // The same of one that goes where a killed run's request may take it away.
  if (ctx_.hidden_files.has_value() && !ctx_.hidden_files->late().empty()) {
    return absl::ZeroDuration();
  }
  bool may_move = !S_ISDIR(entry.attr.st_mode) || ctx_.mountpoints.Below(dir);
  return ctx_.mountpoints.Guarded() && may_move ? absl::ZeroDuration()
                                                : entry.entry_timeout;
}

absl::Duration DirCacheFS::AttrTimeoutFor(InodeId id, mode_t mode) const {
  // A store through a MAP_SHARED mapping (KernelMayWrite) changes the file
  // without invalidating the kernel's cache; a zero timeout makes it ask,
  // and dcfs answers from a descriptor it holds (audit-races F1b). A
  // removed object has left written_ but may still be mapped
  // (formal/kcache.tla's Zero).
  // What is not known to be outside every mountpoint name changes natively,
  // and the NFS client changes what is suspect as unseen. A dead mount's read
  // moves an access time in the same way.
  if (KernelMayWrite(id) || removed_.Contains(id) || !IsKnownOutside(id) ||
      IsSuspect(ctx_, id) || (ctx_.files_unseen && S_ISREG(mode))) {
    return absl::ZeroDuration();
  }
  // And, if the cache missed removals, whatever it has no attributes of.
  if (ctx_.hidden_files.has_value() &&
      ctx_.hidden_files->before().cache_missed_removals) {
    absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
    if (!row.ok() || !row->valid) return absl::ZeroDuration();
  }
  return kKernelCacheTimeout;
}

absl::Status DirCacheFS::RefreshAttrsOf(Request &request, InodeId id) {
  // Always the case for an inode open for writing (its attributes stay
  // unknown while the kernel may be writing to it): the fd is already open,
  // so this is one statx that touches no disk, not a reopen by handle.
  if (HeldFd fd = OpenFdOf(id); fd != nullptr) {
    return RefreshAttrsFromFd(ctx_, request, id, *fd);
  }
  return RefreshAttrs(ctx_, request, id);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryAfterPhase2(
    Request &request, InodeId id, const struct statx &fetched,
    absl::optional_ref<const struct statx> probed) {
  if (fetched.stx_mask != 0) {
    // What phase 3 read, whether or not it could record it.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    ReplyAttr reply = WithStatxLogged(id, row, fetched);
    EntryReply entry{};
    entry.nodeid = static_cast<uint64_t>(id);
    entry.generation = reply.attr.fuse_gen;
    ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
    entry.attr_timeout = ReplyTimeoutFor(request, id, reply);
    entry.entry_timeout = kKernelCacheTimeout;
    return entry;
  }
  absl::StatusOr<EntryReply> entry = EntryFor(request, id);
  if (entry.ok()) return *entry;
  // Last resort: the row's last known attributes, marked unknown already
  // (phase 1), rather than failing an operation that happened. A new
  // object's are its probe's, which the row holds only if its times were
  // times: the probe is replied, as reported. A row with no times (inserted
  // from a statx whose times were not times, not filled since) has nothing
  // to reply: for now the read's error is returned (not logged here; the
  // caller replies it), never a stand-in time. That is interim: row F1358
  // replies the raw times, uncached (design.md, runtime invariant checks).
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  if (!probed.has_value() && !row.times.has_value()) return entry.status();
  // A time that is no time is warned about first: under the daemon's one
  // limit (MayWarnUncached) the line that names the inode and its values
  // goes before the cache's failure to record, which its own lines name.
  ReplyAttr reply = probed.has_value() ? WithStatxLogged(id, row, *probed)
                                       : ReplyAttr{.attr = row};
  LogUncachedReply("reply", entry.status());
  return EntryForThisReply(id, reply);
}

absl::StatusOr<EntryReply> DirCacheFS::EntryForThisReply(
    InodeId id, const ReplyAttr &reply) {
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = reply.attr.fuse_gen;
  ASSIGN_OR_RETURN(entry.attr, StatOf(reply));
  entry.attr_timeout = absl::ZeroDuration();
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

absl::StatusOr<EntryReply> DirCacheFS::EntryOfKnownDirectory(
    InodeId id, const absl::Status &unread) {
  if (!AnswersThoughUnread(unread)) return unread;
  if (IsStub(id)) return unread;
  // (The name still leads to it: a LOOKUP changes no name, and takes one from
  // an object only with its row, which this then does not find.)
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  if (!S_ISDIR(row.st.st_mode) || !row.times.has_value()) return unread;
  LogUnread(id, unread);
  return LastKnownEntry(id, row);
}

absl::StatusOr<EntryReply> DirCacheFS::LastKnownEntry(InodeId id,
                                                      CachedAttr row) const {
  if (ctx_.mountpoints.Covers(id)) {
    row.st = AsAnEmptyDirectory(row.st);
    row.times = {.atime = absl::UnixEpoch(),
                 .mtime = absl::UnixEpoch(),
                 .ctime = absl::UnixEpoch()};
  }
  return EntryForThisReply(id, ReplyAttr{.attr = row});
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttr(Request &request,
                                                       InodeId id,
                                                       ReplyAttr current) {
  // Model: a getattr's first step (GAFrom), refreshed.
  Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
              &ProtocolEvents::GetattrEnd, id, false);
  absl::StatusOr<ReplyAttr> read =
      co_await ReadAttrOfSource(request, id, current);
  // One that was removed meanwhile has no row, and dcfs has a descriptor of it.
  if (auto it = removed_.Find(id); !read.ok() && it != removed_.end()) {
    read = co_await ReadRemovedAttr(request, id, it->second);
  }
  // The frame's result is its End's status.
  co_return scope.Finish(std::move(read));
}

co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttrOfSource(
    Request &request, InodeId id, ReplyAttr current) {
  // The kernel may change it unseen: the row is unknown (`current` says
  // so, read with no syscall since) until its last release (a read
  // moves its access time: unknown on read) or its last FORGET (a write
  // through a mapping), so the backing is read and nothing is recorded
  // (formal/dcfs_atime.tla, HeldRead and WritingFill): through a
  // descriptor dcfs holds (UnseenFdOf), or past the cap by handle, which
  // would otherwise commit a record of unknown values at every request until
  // the FORGET.
  HeldFd open = OpenFdOf(id);
  absl::optional_ref<const FileDescriptor> held = UnseenFdOf(id, open);
  bool recorded =
      !held.has_value() && !MayStoreUnseen(ctx_, id, current.attr.st.st_mode);
  CO_ASSIGN_OR_RETURN(AttrsQuestion question,
                      BeginReadAttrs(ctx_, request, id, held));
  CacheFill snapshot = question.snapshot;
  absl::StatusOr<ReachedObject> answer = co_await AskAttrs(ctx_, question);
  absl::StatusOr<struct statx> read =
      EndReadAttrs(ctx_, request, std::move(question), std::move(answer));
  CO_ASSIGN_OR_RETURN(struct statx stx, std::move(read));
  if (held.has_value()) NoteHeldAttrsRead(ctx_, id, stx);
  if (recorded) {
    AnswerUnrecorded(ctx_, id, "attributes",
                     FillAttrsFromStatx(ctx_, id, snapshot, stx));
  }
  // The row itself (fuse_gen, identity) may have changed meanwhile, e.g.
  // an invalidation by the open's identity check: re-read it.
  CO_ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  co_return WithStatxLogged(id, row, stx);
}

absl::StatusOr<ReplyAttr> DirCacheFS::FreshAttr(
    Request &request, InodeId id, ReplyAttr current,
    std::optional<InterruptionPoint> interruption_point) {
  if (current.attr.valid) {
    // Model: a getattr's first step (GAFrom), served. Every caller read
    // `current` from the cache with no syscall since. A held file's row is
    // unknown (HeldUnknown), so a held one never returns here.
    Scope scope(*ctx_.events, ctx_, &ProtocolEvents::GetattrBegin,
                &ProtocolEvents::GetattrEnd, id, true);
    return current;
  }
  // The caller's interruption point, if it has one, before a backing read.
  if (interruption_point.has_value()) {
    RETURN_IF_ERROR(CheckInterrupted(ctx_, request, *interruption_point));
  }
  InlineIo io;
  co::Request<absl::StatusOr<ReplyAttr>> run(io,
                                             ReadAttr(request, id, current));
  return AnswerAtOnce(io, run);
}

void DirCacheFS::DropKernelAttrs(std::span<const InodeId> ids,
                                 std::string_view op) const {
  for (InodeId id : ids) {
    if (absl::Status dropped =
            ctx_.kernel_cache->DropAttributes(static_cast<uint64_t>(id));
        !dropped.ok()) {
      // A handler runs only after INIT, and an inode the kernel does not
      // hold is no failure (SessionLoop::DropAttributes). A connection aborted
      // (EINVAL) fails every later request too, and after any other error the
      // loop ends the connection, and with it what the kernel has kept. Any
      // failure is still an error dcfs produced, at ERROR, as a
      // failed reply is (FuseRequest::ReplyFailureAndLogIfNotOk).
      LOG(ERROR) << op << ": the drop of inode " << id
                 << "'s cached attributes failed with " << dropped
                 << "; the kernel may keep the old attributes unless the "
                    "connection was aborted";
    }
  }
}

void DirCacheFS::EndWriting(const AnswerMark &mark, InodeId id, bool stored) {
  EndWrites(ctx_, id);
  holds_.EndWriting(mark, id);
  if (stored) {
    NoteMutationRow(ctx_);
  } else if (!ctx_.dirty.any) {
    ctx_.dirty.some_left_out = true;
  }
}

bool IsXattrRace(const absl::Status &status) {
  return CarriedErrno(status) == ERANGE;
}

namespace {

// Says, if verbose logging is on, that an xattr read raced a writer and
// stays unknown. A VLOG_IS_ON guard on LOG(INFO), not VLOG(1): the style
// check counts a VLOG as a const local (tools/style_checks_allow.txt).
void NoteXattrRace(std::string_view op, InodeId id, std::string_view name) {
  if (VLOG_IS_ON(1)) {
    LOG(INFO) << op << ": xattr " << EscapeBytes(name) << " of inode " << id
              << " changed while it was read, leaving it unknown";
  }
}

}  // namespace

void NoteXattrReadFailure(std::string_view op, InodeId id,
                          std::string_view name, const absl::Status &status) {
  if (IsXattrRace(status)) {
    NoteXattrRace(op, id, name);
  } else if (!status.ok() && !absl::IsNotFound(status)) {
    LOG(ERROR) << op << ": could not read xattr " << EscapeBytes(name)
               << " of inode " << id << " back, leaving it unknown: " << status;
  }
}

namespace {

// A side-effect xattr phase 3 read: its name, and its value (nullopt:
// absent).
struct XattrRead {
  std::string_view name;
  std::optional<std::string> value;
};

}  // namespace

struct statx DirCacheFS::AttrChangePhase3(
    Request &request, Mutation &mutation, InodeId id,
    absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op) {
  // Open for writing, with no side-effect xattr to read back: the
  // attributes are all phase 3 would record, and WriteAttrs keeps them
  // unknown while the open lasts (BeginWriting), so the record would store
  // values nothing reads as current. No transaction: the row is dirty since
  // phase 1 and stays unknown, as a crash right now would leave it
  // (formal/dcfs_atime.tla: FSetRecordsNothing). The statx is still made,
  // for the reply.
  if (xattrs.empty() && holds_.IsWriting(id)) {
    std::vector<AttrsRead> reads;
    ReadAttrs(request, id, fd, op, reads);
    mutation.End();
    if (reads.empty()) return {};
    return reads.front().stx;
  }
  return AttrChangePhase3(request, mutation, id, fd, xattrs, op,
                          [] { return absl::OkStatus(); });
}

struct statx DirCacheFS::AttrChangePhase3(
    Request &request, Mutation &mutation, InodeId id,
    absl::optional_ref<const FileDescriptor> fd,
    std::span<const std::string_view> xattrs, std::string_view op,
    absl::FunctionRef<absl::Status()> own) {
  // The reads, with the mutation in flight (the model's A_dstat).
  std::vector<AttrsRead> reads;
  ReadAttrs(request, id, fd, op, reads);
  std::vector<XattrRead> values;
  for (std::string_view name : xattrs) {
    absl::StatusOr<std::optional<std::string>> value =
        ReadPhase3Xattr(ctx_, request, id, name, fd);
    if (!value.ok()) {
      NoteXattrReadFailure(op, id, name, value.status());
      continue;
    }
    values.push_back({.name = name, .value = *std::move(value)});
  }
  // One transaction (the model's A3; A3Failed if it fails whole).
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(Phase3Step(ctx_, op, own));
    RETURN_IF_ERROR(RecordAttrs(mutation, reads, op));
    for (const XattrRead &read : values) {
      RETURN_IF_ERROR(Phase3Step(ctx_, op, [&] {
        return RecordPhase3Xattr(ctx_, mutation, id, read.name, read.value);
      }));
    }
    return absl::OkStatus();
  });
  LogPhase3Failure(op, recorded);
  mutation.End();
  // Nothing read: stx_mask 0.
  if (reads.empty()) return {};
  return reads.front().stx;
}

void DirCacheFS::MutationReturned(const Mutation &mutation,
                                  const absl::Status &status, bool journaled) {
  ctx_.events->MutationSyscall(ctx_, status);
  if (!status.ok()) {
    DropKernelAttrs(mutation.Ids(), absl::StrCat("a change (", status, ")"));
    return;
  }
  // One that took a change since is not read-only from the start on.
  ctx_.source_read_only_at_start = false;
  if (journaled) NoteProof(ctx_, mutation);
}

void DirCacheFS::NoteBackingAccess(std::string_view what, absl::Time at) {
  // Infinite after InfinitePast's seconds, which are further back than an
  // absl::Duration reaches.
  absl::Duration idle =
      at - absl::FromUnixSeconds(last_backing_access_.exchange(
               absl::ToUnixSeconds(at), std::memory_order_relaxed));
  if (idle > kIdleThreshold && idle != absl::InfiniteDuration()) {
    LOG(INFO) << "first backing access after "
              << absl::FormatDuration(absl::Trunc(idle, absl::Seconds(1)))
              << " idle (" << what << ")";
  }
}

absl::Status DirCacheFS::AnswerToFailedMake(
    Request &request, const FuseRequest *absl_nullable asked_again,
    InodeId parent, std::string_view name, absl::Status failed,
    std::optional<InodeId> linked) {
  // First, for it makes an NFS client forget that the name was absent.
  bool made = MadeAllTheSame(request, parent, name, failed);
  absl::StatusOr<LookupResult> now = ReresolveName(request, parent, name);
  NoteBestEffort("resolving a name after a failure", now.status());
  RefreshAfterFailure(request, std::to_array({parent}));
  // Best effort, as Setattr: the op's own error is what gets replied.
  if (linked.has_value()) {
    NoteBestEffort("refresh after a failed link",
                   RefreshAttrsOf(request, *linked));
  }
  // One that could not be looked at may be there.
  bool absent = now.ok() && now->kind == LookupResult::Kind::kNegative;
  if (absent) return failed;
  absl::Status answer = asked_again == nullptr
                            ? failed
                            : AskedAgain(*asked_again, parent, name, failed);
  if (made && StatusToErrno(answer) != ESTALE) {
    // Nobody makes the call again.
    return CreatedButNotCompleted(parent, name, failed);
  }
  return answer;
}

absl::Status DirCacheFS::AskedAgain(const FuseRequest &req, InodeId parent,
                                    std::string_view name,
                                    absl::Status failed) {
  int error = StatusToErrno(failed);
  if (error == EEXIST || error == ENOENT) return failed;
  // Made again, it may succeed.
  if (StatusToErrno(AsTheSourceAnswers(failed)) == ESTALE) return failed;
  if (!req.CallerIsShownAProgram(opts_.proc_dir)) return failed;
  absl::Status again = ErrnoToStatus(
      ESTALE,
      absl::StrCat("Asks for the name again after: ", failed.ToString()));
  failed_makes_.insert_or_assign(req.caller_thread(),
                                 FailedMake{.opcode = req.opcode(),
                                            .parent = parent,
                                            .name = std::string(name),
                                            .error = std::move(failed)});
  return again;
}

absl::Status DirCacheFS::AsTheSourceAnswers(absl::Status failed) const {
  if (!ctx_.filesystem.passes_on_a_stale_handle || !OfAStaleHandle(failed)) {
    return failed;
  }
  return ErrnoToStatus(ESTALE, failed.ToString());
}

std::optional<absl::Status> DirCacheFS::TakeFailedMake(
    const FuseRequest &req, const ProtocolRequest &request) {
  auto make = FailedMakeOf(req);
  if (make == failed_makes_.end()) return std::nullopt;
  // A LINK's nodeid is the directory of its new name.
  std::string_view name =
      req.opcode() == FUSE_LINK ? request.newname : request.name;
  bool names_it =
      req.nodeid() == make->second.parent && name == make->second.name;
  if (names_it &&
      (request.op == Op::kLookup || req.opcode() == make->second.opcode)) {
    absl::Status error = std::move(make->second.error);
    failed_makes_.erase(make);
    return error;
  }
  // What a walk asks of the directories and symlinks on its way (Linux
  // v7.3-rc7): fs/fuse/dir.c:fuse_dentry_revalidate and fuse_lookup,
  // fuse_get_link, fuse_perm_getattr, and fs/fuse/acl.c:fuse_get_inode_acl.
  // No ACCESS: dcfs's mount has default_permissions (fuse_permission).
  // Pinned: FuseAbsentNameFactsTest.TheRepeatedWalkSendsFourKindsOfRequest
  bool of_a_walk = request.op == Op::kLookup || request.op == Op::kReadlink ||
                   request.op == Op::kGetattr || request.op == Op::kGetxattr;
  // What the kernel sends with nobody waiting for it (fs/fuse/req.c:
  // fuse_simple_background, Linux v7.3): for what the thread did before the
  // make, and it may come this late (fs/fuse/dev.c:flush_bg_queue).
  // Read, not pinned: a kernel that does not name the thread in them changes
  // nothing here
  bool of_before = request.op == Op::kRelease ||
                   request.op == Op::kReleasedir || request.op == Op::kRead ||
                   request.op == Op::kWrite;
  if (!of_a_walk && !of_before) failed_makes_.erase(make);
  return std::nullopt;
}

absl::StatusOr<NewChild> DirCacheFS::CreateChild(
    Request &request, InodeId parent, std::string_view name,
    DiskRef<absl::StatusOr<NameWas>(const Mutation &mutation,
                                    const FileDescriptor &parent_fd)>
        do_create,
    const FuseRequest *absl_nullable asked_again, bool open_for_write) {
  RETURN_IF_ERROR(PrepareNames(request, {{parent, name}}));

  // Phase 1: mark (parent, name) unknown before touching the backing
  // filesystem, so a crash between here and phase 3 leaves "unknown"
  // (resolved on the next lookup) rather than stale; every other name of
  // `parent` keeps its state. Also marks `parent`'s attributes unknown
  // (refreshed below).
  ASSIGN_OR_RETURN(Mutation mutation, BeginCreate(ctx_, parent, name));

  // Phase 2: the op-specific backing syscall, against a parent fd opened
  // once and shared with phase 3 below. On failure (EEXIST, ENOENT, ...)
  // `name` is re-resolved from the backing filesystem before the error is
  // returned, so phase 1's "unknown" doesn't linger on a name nothing else
  // is going to change -- e.g. a failed mkdir of an already-existing
  // directory must not leave that directory's own ".." unresolvable.
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx_, request, parent, O_RDONLY | O_DIRECTORY));
  ctx_.events->MutationSyscallStarting(ctx_);
  absl::StatusOr<NameWas> created = do_create(mutation, parent_fd);
  // Model: CreateSyscall.
  MutationReturned(mutation, created.status(),
                   /*journaled=*/created.ok() && *created == NameWas::kAbsent);
  if (!created.ok()) {
    mutation.End();
    return AnswerToFailedMake(request, asked_again, parent, name,
                              std::move(created).status());
  }
  NamesChanged({parent});

  // Phase 3, one transaction (row F1513; RecordNewChild): the new
  // child and `parent`'s attributes, the dentry and the attributes only if
  // this mutation Owns `parent`. The object now exists, but the reply must
  // name it by a row, so a failure to record it is the one phase-3 failure
  // still replied: as EEXIST (CreatedButNotCompleted; the name stays
  // unknown, and the next lookup finds the object). A failure of the
  // parent's attributes alone is logged, not replied (audit-races F7).
  bool probed = false;
  absl::StatusOr<NewChild> child =
      RecordNewChild(ctx_, request, mutation, parent, parent_fd, name,
                     open_for_write, &probed);
  mutation.End();
  // The create changed `parent` (its modify fields, and its link count for
  // a directory), which the kernel marks stale without moving its
  // attr_version on a success, and not at all on an error reply
  // (fs/fuse/dir.c: create_new_entry, fuse_create_open, fuse_dir_changed,
  // Linux v7.3-rc7): dropped, after phase 3, success or not
  // (formal/kcache.tla's drop_after_change and error_paths).
  // Read, not pinned: nothing rests on it
  DropKernelAttrs(std::to_array({parent}), "create");
  if (!child.ok()) {
    // A probe that found the name gone again (ENOENT, before any statx saw
    // the object) is replied as it is: the kernel's negative entry is then
    // right, and EEXIST would not be true.
    if (!probed && CarriedErrno(child.status()) == ENOENT) {
      // An errno in it is the backing filesystem's (the probe), but not
      // recording a backing change that happened is dcfs's failure: marked,
      // so the handler logs it at ERROR.
      return MarkProducedByDcfs(absl::StatusBuilder(child.status())
                                << "while probing the new child");
    }
    // Any other failure leaves an object the backing has: EEXIST, the one
    // error reply on which the kernel drops its negative entry of the name
    // (fs/fuse/dir.c: create_new_entry, fuse_atomic_open, Linux v7.3-rc7;
    // formal/kcache.tla's create_error), so that its next lookup finds it.
    // Pinned: FuseAbsentNameFactsTest.EexistMakesTheKernelAskAgainAndEnospcDoesNot
    if (!probed) {
      return CreatedButNotCompleted(parent, name,
                                    absl::StatusBuilder(child.status())
                                        << "while probing the new child");
    }
    return CreatedButNotCompleted(parent, name, child.status());
  }
  return *std::move(child);
}

namespace {

// The record a written file's last FORGET makes, in the caller's transaction,
// its guard advanced before anything was read of it (AdvanceGuard;
// known_bugs/forget_not_a_guard_event): its dirty row an unseen store's
// unless it is `unchanged` (ReconcileWritten; known_bugs/
// forget_marks_nothing); then `fill`, what was read of it, if anything; then
// the end of its written hold. formal/dcfs_atime.tla, FForget.
absl::Status RecordWrittenForgotten(Context &ctx, InodeId id, bool unchanged,
                                    absl::FunctionRef<absl::Status()> fill) {
  if (!unchanged) RETURN_IF_ERROR(MarkUnseenStore(ctx, id));
  RETURN_IF_ERROR(fill());
  return EndWrittenHold(ctx, id);
}

// Those of `ids` that `written` has something of: an entry, or a lost name.
std::vector<InodeId> InWritten(const WrittenFiles &written,
                               std::span<const InodeId> ids) {
  std::vector<InodeId> in;
  absl::c_copy_if(ids, std::back_inserter(in), [&written](InodeId id) {
    return written.Contains(id) || written.LostAName(id);
  });
  return in;
}

}  // namespace

void DirCacheFS::ReconcileWritten(Request &request,
                                  std::span<const InodeId> ids) {
  // See design.md "mmap after close" (held-fd workaround), and
  // formal/dcfs_atime.tla, FForget (row F3014). The kernel forgot each of
  // `ids` (distinct: it forgets each once, and written_ holds each once), so
  // no mapping of it is left to store. A file that reads as its last release
  // read it (StoreFields) and has no capability is as the sync point that
  // cleared its row left it on the disk: no mark, and no start after a power
  // loss reads it. (A capability may have gone unseen all the same:
  // known_bugs/forget_trusts_store_fields; and one found absent after that
  // sync point may come back at a power loss, so none is recorded then:
  // MayRecordCapability.)

  // First each file alone, with no transaction open: it leaves written_;
  // its FORGET is a guard event (known_bugs/forget_not_a_guard_event); its
  // held descriptor's statx (no disk). Then one transaction for the batch,
  // at normal durability: each file's record, an unseen store's mark if a
  // sync point cleared its row since the open (MarkUnseenStore), and the
  // end of its written hold (EndWrittenHold).
  struct Forgotten {
    InodeId id;
    CacheFill snapshot;
    std::optional<struct statx> fresh;
    bool unchanged;
  };
  std::vector<Forgotten> forgotten;
  // Over each statx of a held descriptor too: a file that has left written_ has
  // its attributes unknown until the record, and nothing can store to it, so an
  // answer reads them from the source, as they stay.
  // A FORGET of any other file changes no set, and marks nothing: most are
  // such, in batches, and a mark of them all churns the clock's tables.
  std::vector<InodeId> in_written = InWritten(written_, ids);
  AnswerMark mark(ctx_.answers, in_written);
  for (InodeId id : in_written) {
    if (!written_.Contains(id)) {
      written_.Take(mark, id);  // Its LoseName, if any.
      continue;
    }
    std::optional<WrittenFiles::StoreFields> released = written_.ReleasedOf(id);
    std::optional<FileDescriptor> held = written_.Take(mark, id);
    AdvanceGuard(ctx_, id);
    absl::StatusOr<CachedAttr> cached = GetAttr(ctx_, id);
    if (!cached.ok()) {
      // NotFound: gone already (invalidated, or deleted with its last
      // link).
      if (!absl::IsNotFound(cached.status())) {
        LOG(ERROR) << "could not read the cached attributes of written "
                   << "inode " << id
                   << " to reconcile them: " << cached.status();
        // Its written hold stays, and with it its entry (as a failed
        // record's, below).
        written_.Add(mark, id);
      }
      continue;
    }
    std::optional<struct statx> fresh;
    CacheFill snapshot{};
    if (held.has_value()) {
      // The held descriptor is the object itself (it pins it: no recycled
      // inode number to check for), and the statx touches no disk.
      snapshot = BeginFill(ctx_);
      BackingCall(request, "StatFd");
      absl::StatusOr<struct statx> stx = StatFd(ctx_, request, *held);
      if (stx.ok()) {
        fresh = *stx;
      } else {
        LOG(WARNING) << "could not re-read the attributes of written inode "
                     << id << " through its held descriptor: " << stx.status();
      }
    }
    // Its last link went behind dcfs's back since its last close (dcfs's
    // own unlink retires the row and drops the held descriptor): nothing
    // reaches it any more, so the row goes, as the row-lifetime rule says.
    if (fresh.has_value() && fresh->stx_nlink == 0) {
      // A failed delete leaves the row and its written hold: the entry
      // stays with it, as a failed record's does (below).
      if (absl::Status deleted = ForgetRemoved(id); !deleted.ok()) {
        LogPhase3Failure("FORGET reconciliation", deleted);
        written_.Add(mark, id);
      }
      continue;
    }
    // A statx time that is no time is no answer, as the failed statx above
    // is: the attributes stay unknown, for the next access to re-read, as
    // they do with no held descriptor (past written_'s cap).
    if (fresh.has_value() && !StatxTimes(*fresh).has_value()) {
      // Logged as every reply path's is.
      LogBadTimes(id, WithStatx(*cached, *fresh));
      fresh = std::nullopt;
    }
    bool unchanged =
        fresh.has_value() && released.has_value() &&
        *released == WrittenFiles::StoreFields::Of(*fresh) &&
        absl::IsNotFound(GetXattr(ctx_, id, kCapabilityXattr).status());
    forgotten.push_back(Forgotten{.id = id,
                                  .snapshot = snapshot,
                                  .fresh = fresh,
                                  .unchanged = unchanged});
  }
  if (forgotten.empty()) return;
  absl::Status recorded = ctx_.db.Transaction([&]() -> absl::Status {
    for (const Forgotten &f : forgotten) {
      // The row is there: the loop above read it (GetAttr), and nothing
      // since deletes another inode's row (ForgetRemoved deletes only the
      // one it is given), on the loop's one thread.
      RETURN_IF_ERROR(RecordWrittenForgotten(
          ctx_, f.id, f.unchanged, [&]() -> absl::Status {
            if (!f.fresh.has_value()) return absl::OkStatus();
            return FillAttrsFromStatx(ctx_, f.id, f.snapshot, *f.fresh);
          }));
    }
    return absl::OkStatus();
  });
  if (!recorded.ok()) {
    // A failed commit (SQLITE_FULL, an I/O error): the written holds stay
    // (undone whole), and so does each entry in written_ (no descriptor),
    // as a failed last release keeps its hold: a later last FORGET records
    // again, or the next start's late close marks the row an unseen
    // store's (the conservative side). No lookup is left, which
    // formal/lifetime.tla's HeldOnlyWhileWritten does not allow: that
    // model has no database failures (formal/README.md).

    for (const Forgotten &f : forgotten) written_.Add(mark, f.id);
    LOG(ERROR) << "could not record the attributes of " << forgotten.size()
               << " written inode(s) forgotten by the kernel (the first "
               << forgotten.front().id
               << "), leaving them unknown: " << recorded;
  }
}

absl::StatusOr<LookupResult> DirCacheFS::ReresolveName(Request &request,
                                                       InodeId parent,
                                                       std::string_view name) {
  // Model: RenameFailed2 before a rename's second re-resolve.
  ctx_.events->Reresolve(ctx_, parent, name);
  absl::StatusOr<LookupResult> resolved =
      LookupOrPopulate(ctx_, request, parent, name);
  return resolved;
}

bool DirCacheFS::MadeAllTheSame(Request &request, InodeId parent,
                                std::string_view name,
                                const absl::Status &failed) {
  if (!ctx_.hidden_files.has_value()) return false;
  // The kernel asks only for a name that it knows to be of no file.
  bool exists = CarriedErrno(failed) == EEXIST;
  absl::StatusOr<bool> there =
      exists ? true : ServerHasName(ctx_, request, parent, name);
  LogIfFailed(there, "whether a name was made by a call that failed");
  if (!there.value_or(true)) return false;
  NamesChanged({parent});
  DropKernelAttrs(std::to_array({parent}), "a name made by a failed call");
  return !exists && there.ok();
}

void DirCacheFS::RefreshAfterFailure(Request &request,
                                     std::span<const InodeId> parents) {
  for (InodeId parent : parents) {
    NoteBestEffort("refresh after a failed change of names",
                   RefreshAttrsOf(request, parent));
  }
}

bool DirCacheFS::HasReinstated() {
  return removed_.identities().AnyReinstated();
}

bool DirCacheFS::SettleReinstated(Request &request) {
  return !HasReinstated() || SettleEachReinstated(request);
}

bool DirCacheFS::SettleEachReinstated(Request &request) {
  RemovedIdentities &identities = removed_.identities();
  bool all_read = true;
  // UpsertInode's marks end here, its commit made or rolled back.
  std::vector<AnswerMark> reinstating = identities.TakeMarks();
  // Row and record are both there from the row's commit until the record goes
  // here, also over NoteRowBack's reopen, and an answer from either is right:
  // the record reads the object through its descriptor, and the row says that
  // its attributes are not known (ReinstateInode), so they are read too.
  AnswerMark mark(ctx_.answers, identities.ReinstatedIds());
  // Each id stays noted until it is in written_ or needs no place there:
  // NoteRowBack calls the source, and the ids after it must be found meanwhile
  // (MayBePunched, ForgetRecord). The round is over a copy, so it ends.
  std::vector<InodeId> noted(identities.ReinstatedIds().begin(),
                             identities.ReinstatedIds().end());
  for (InodeId id : noted) {
    // Noted twice (a row given back, rolled back and given back again in
    // one request), and let go at the first.
    auto removed = removed_.Find(id);
    if (removed != removed_.end()) {
      absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
      if (row.ok()) {
        NoteRowBack(mark, request, id, removed->second);
        removed_.Erase(mark, id);
        tmpfiles_.erase(id);
      } else if (!absl::IsNotFound(row.status())) {
        // Whether the row is there is unknown: it stays noted, and is read
        // again at the next settle. Meanwhile the record answers for the
        // nodeid, from the backing.
        LOG(ERROR) << "could not read whether inode " << id
                   << " got its row back from its removed record: "
                   << row.status();
        all_read = false;
        continue;
      }
      // Else rolled back: the record answers for the nodeid still, and the
      // next resolve of the object gives it its row back.
    }
    identities.Settled(mark, id);
  }
  return all_read;
}

void DirCacheFS::NoteRowBack(const AnswerMark &mark, Request &request,
                             InodeId id, const RemovedFile &removed) {
  // Its row came back unknown (ReinstateInode: a relinked object is a
  // written file); its last FORGET reconciles it. A removed object has no
  // written_ entry until here (RetiredInMemory takes it, BeginWriting adds
  // none), so it holds no descriptor. Its written hold committed with the
  // row (ReinstateInode), and nothing since made it an open's: an open's
  // HoldInode keeps a row's kind, and MarkHeld turns one into an open's
  // only at DESTROY (KeepHolds; FileHolds::Reconcile's writes only a missing
  // row).
  written_.Add(mark, id);
  if (!written_.HasRoom()) return;
  // Through an O_PATH descriptor of the object the record holds, as a
  // written file's last release keeps one (design.md "mmap after close"):
  // replies until the FORGET read it with no reopen by handle, and the
  // FORGET reconciles it to its current attributes. Without one (no room,
  // or the reopen failed), the FORGET leaves it unknown and dirty.
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd =
      ReopenFd(*removed.fd, O_PATH | O_CLOEXEC);
  if (!path_fd.ok()) {
    LOG(WARNING) << "could not hold relinked inode " << id
                 << " until its FORGET: " << path_fd.status();
    return;
  }
  // Hold refuses only an inode with no entry, one that holds a descriptor,
  // one that has lost a name (RetiredInMemory's Take forgot that, and the
  // record is of an object retired so), or no room, each excluded: a refusal
  // is a broken invariant, logged, not replied, the link having happened.
  if (absl::Status held = written_.Hold(mark, id, *std::move(path_fd));
      !held.ok()) {
    LOG(ERROR) << "NoteRowBack: " << held;
  }
}

void DirCacheFS::ForgetEveryRecord(Request &request) {
  for (InodeId id : removed_.Ids()) {
    ForgetRecord(request, id, ReinstatedHold::kWritten);
  }
}

void DirCacheFS::ForgetRecord(Request &request, InodeId id,
                              ReinstatedHold hold) {
  deletes_.Forgotten(id);
  auto it = removed_.Find(id);
  if (it == removed_.end()) return;
  const RemovedFile &removed = it->second;
  // Over the row's record too, and its reads of the source: until the record
  // goes it answers for the nodeid from the object itself, as the row beside
  // it does (SettleEachReinstated).
  AnswerMark mark(ctx_.answers, id);
  // Named by a link of dcfs's, or by one behind it that a resolve found (the
  // row it gave back is not settled yet: SettleReinstated).
  if (removed.named || removed_.identities().Reinstated(id)) {
    RecordNamedRow(mark, request, id, removed, hold);
  }
  removed_.Erase(mark, id);
}

void DirCacheFS::RecordNamedRow(const AnswerMark &mark, Request &request,
                                InodeId id, const RemovedFile &removed,
                                ReinstatedHold hold) {
  // The row may be there already: a resolve gave it back, with a written
  // hold (ReinstateInode), and SettleReinstated could not read that it had
  // (its read failed), so the object never reached written_. It goes there
  // now, also if the row cannot be read again, so that the hold has an owner
  // until something ends it: at a last FORGET (kNone) the ReconcileWritten
  // that follows, or, if that fails, a later one, as any written file's. From
  // DESTROY (kWritten) the hold stays, for the next start's late close.
  absl::StatusOr<CachedAttr> row = GetAttr(ctx_, id);
  if (!absl::IsNotFound(row.status())) {
    written_.Add(mark, id);
    LOG_IF(ERROR, !row.ok())
        << "could not read whether inode " << id << ", which a link "
        << "named but could not record, has a row (if not, its NFS "
        << "handles will get ESTALE): " << row.status();
    return;
  }
  absl::Status recorded = RecordNamedRemoved(
      ctx_, request, mark, id, removed.row.fuse_gen, *removed.fd, hold);
  LOG_IF(ERROR, !recorded.ok())
      << "inode " << id << " has a name on the backing filesystem that "
      << "a link gave it but could not record, and no row: its NFS "
      << "handles will get ESTALE: " << recorded;
}

absl::Status DirCacheFS::ForgetRemoved(InodeId id) {
  absl::Status status = DeleteInode(ctx_, id);
  // Already gone is fine: nothing else can be relying on the row.
  if (absl::IsNotFound(status)) status = absl::OkStatus();
  return status;
}

bool DirCacheFS::KeepsWriteFd(const BackingFile &file) const {
  return !file.backing_id.has_value() || ctx_.filesystem.flushes_at_close;
}

bool DirCacheFS::CloseCanFail(bool writable) const {
  return writable && ctx_.filesystem.flushes_at_close;
}

absl::StatusOr<FileDescriptor> DirCacheFS::OpenToWrite(
    Request &request, const BackingFile &shared, int flags) {
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> opened = ReopenFd(
      shared.fd, (flags & (O_ACCMODE | O_APPEND | O_NONBLOCK)) | O_CLOEXEC);
  NoteIfRootIsRefused(ctx_, opened.status());
  return opened;
}

bool DirCacheFS::StampAtime(Request &request, InodeId id, SourceReads reads) {
  ClockReading now = ctx_.now();
  // Without a time none is recorded; RunDueSyncPoint, which reads the clock
  // after each request, logs why.
  if (!now.ok()) return true;
  auto source_stamps = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return SourceStamps(ctx_, request, opts_.proc_dir, id, *now);
  };
  auto touch_atime = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return TouchAtime(ctx_, id, absl::ToTimespec(*now),
                      DiskRef<absl::StatusOr<bool>()>(source_stamps));
  };
  auto read_attrs = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                        kMayWaitForDisk) -> absl::StatusOr<struct stat> {
    ASSIGN_OR_RETURN(CachedAttr row, GetAttr(ctx_, id));
    ASSIGN_OR_RETURN(ReplyAttr fresh,
                     FreshAttr(request, id, ReplyAttr{.attr = row}));
    return StatOf(fresh);
  };
  auto stamp_on_source = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    BackingCall(request, "StampOnSource");
    LogIfFailed(StampOnSource(ctx_, request, id),
                "the source could not take the access time either");
  };
  bool answered = true;
  absl::Status stamped = [&](bool &read_answered) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                             kMayWaitForDisk) -> absl::Status {
    ASSIGN_OR_RETURN(AtimeTouch touch, touch_atime());
    if (touch != AtimeTouch::kUnknownAttrs || reads == SourceReads::kNone) {
      return absl::OkStatus();
    }
    // The mount's rule needs the source's times: read now.
    absl::StatusOr<struct stat> read = read_attrs();
    read_answered = !IsReadFailure(read.status());
    ASSIGN_OR_RETURN(struct stat st, std::move(read));
    ASSIGN_OR_RETURN(touch, touch_atime());
    if (touch != AtimeTouch::kUnknownAttrs) return absl::OkStatus();
    // The cache could not record them either. The rule goes by those a program
    // is shown: the row's access time may be later than the source's.
    RawTimes shown = {
        .atime = st.st_atim, .mtime = st.st_mtim, .ctime = st.st_ctim};
    ASSIGN_OR_RETURN(std::optional<struct timespec> due,
                     DueAtime(ctx_, shown, absl::ToTimespec(*now)));
    if (!due.has_value()) return absl::OkStatus();
    if (!IsKnownOutside(id)) {
      // Nothing is recorded of what may be below a mountpoint name: its time is
      // the source's alone.
      stamp_on_source();
      return absl::OkStatus();
    }
    return FailedPreconditionErrorBuilder()
           << "nor its attributes, read from the source for that";
  }(answered);
  if (!stamped.ok()) {
    LOG(WARNING) << "Could not record the access time of inode " << id
                 << " in the cache: " << stamped;
    // The source keeps it instead: read as the program did, once. The row goes
    // on saying the old time until its attributes are read again (F3122).
    if (reads == SourceReads::kAll ||
        (reads == SourceReads::kUntilOneFails && answered)) {
      stamp_on_source();
    }
  }
  return answered;
}

void DirCacheFS::EndLastOpen(Request &request, const AnswerMark &mark,
                             InodeId id, const FileDescriptor &fd, bool writes,
                             bool xattrs, absl::FunctionRef<bool()> still_last,
                             struct statx &released) {
  auto end_hold = [&] {
    if (!still_last()) return false;
    holds_.LetGo(mark, id);
    return true;
  };
  // (For a writer nothing here waits, so no other open comes.)
  bool recorded = writes;
  if (writes) {
    holds_.LetGo(mark, id);
    // The last writer's own release has nothing to record: its row is a
    // mutation's since BeginWriting, kept by every sync point while it was
    // written, EndWriting has just touched the guard, and the attributes
    // stay unknown, with its written hold, until the last FORGET
    // (FileHolds::Reconcile keeps the row while written_ holds the file).
    if (absl::Status ended = holds_.Reconcile(mark, id); !ended.ok()) {
      // As a failed record (below): the hold goes on, so that its
      // held_inodes row never outlives it (formal/dcfs.tla's
      // HeldMarkExact), until a later last release or the next start
      // (cache::RecoverDirty) ends it.
      holds_.Hold(mark, id);
      LOG(WARNING) << "Release: could not end the hold of inode " << id
                   << ", left held: " << ended;
    }
  } else {
    // Whether the inode has a row is the row's to say, not removed_'s: a
    // removed object that got its row back before its settle has both, and
    // its hold's row ends here too (FillReleasedAttrs records nothing for
    // an inode with no row). A written file's xattrs are recorded in the
    // same record.
    if (absl::Status filled =
            FillReleasedAttrs(ctx_, request, id, fd, IsWrittenFile(id), xattrs,
                              end_hold, &released);
        !filled.ok()) {
      // The record is the step that ends the hold (HeldFill), so a failed
      // one leaves the file held: no record makes its attributes current
      // until a later last release records (WriteAttrs: MayStoreUnseen),
      // and its held_inodes row, which the transaction left, ends at the
      // next start (cache::RecoverDirty) if no release records first.
      holds_.Hold(mark, id);
      LOG(WARNING) << "Release: could not record the attributes of inode " << id
                   << " read through its held descriptor, leaving "
                   << "them unknown: " << filled;
    }
    holds_.MarkRecorded(mark, id);
    recorded = !holds_.Holds(id);
  }
  // What a written file's last FORGET compares with (ReconcileWritten): a file
  // that is still so owes nothing but its dirty row. A record that failed left
  // none for what a mapping stored since the last sync point.
  if (recorded && released.stx_mask != 0) {
    written_.NoteReleased(id, WrittenFiles::StoreFields::Of(released));
  }
}

void DirCacheFS::HoldUntilForget(Request &request, const AnswerMark &mark,
                                 InodeId id, const FileDescriptor &fd) {
  // See design.md "mmap after close" (held-fd workaround): a written file
  // keeps an O_PATH descriptor until its last FORGET, which pins the
  // backing inode for the reconciliation there. O_PATH: no open file the
  // backing filesystem would see (no writer, no lease), only a reference.
  // At most written_.max_held() of them (review M-1): beyond that the file
  // holds none, and its FORGET is the phase 1 alone. One held since an earlier
  // close is the same object (it pins it) and stays: no reopen, and none
  // lost to EMFILE.
  // Nor any that may be on a name that is to go with the last descriptor on it
  // (WrittenFiles::LoseName).
  if (!written_.Contains(id) || written_.Holds(id) || written_.LostAName(id)) {
    return;
  }
  if (!written_.HasRoom()) {
    // At cap 0 the constructor said so already.
    if (written_.max_held() > 0 &&
        !held_cap_logged_.exchange(true, std::memory_order_relaxed)) {
      LOG(WARNING) << "Release: " << written_.held()
                   << " written files already "
                   << "hold a descriptor (the cap); files written from now "
                      "on hold none until some are forgotten, and their "
                      "last FORGET marks their attributes unknown instead";
    }
    return;
  }
  BackingCall(request, "ReopenFd");
  absl::StatusOr<FileDescriptor> path_fd = ReopenFd(fd, O_PATH | O_CLOEXEC);
  absl::Status held = path_fd.ok()
                          ? written_.Hold(mark, id, *std::move(path_fd))
                          : path_fd.status();
  if (!held.ok()) {
    LOG(WARNING) << "Release: could not hold written inode " << id
                 << " until its FORGET (its reconciliation there will "
                    "mark its attributes unknown instead): "
                 << held;
  }
}

absl::StatusOr<EntryReply> DirCacheFS::EntryBelow(Request &request, InodeId dir,
                                                  std::string_view name) {
  ASSIGN_OR_RETURN(LookupResult found,
                   LookupOrPopulate(ctx_, request, dir, name));
  if (found.kind == LookupResult::Kind::kNegative) return EntryReply{};
  ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, found.id));
  entry.entry_timeout = NameTimeoutIn(request, dir, entry);
  return entry;
}

bool DirCacheFS::IsUnnamedTmpfile(InodeId id) const {
  return tmpfiles_.contains(id);
}

bool DirCacheFS::HasOpenFiles(InodeId id) const {
  return open_files_.FileOf(id) != nullptr;
}

HeldFd DirCacheFS::OpenFdOf(InodeId id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  return file == nullptr ? HeldFd() : file->fd;
}

Lifetime DirCacheFS::LifetimeOf(InodeId id) const {
  Lifetime kept;
  kept.lookups = lookups_.Counted(id).value_or(0);
  if (auto it = removed_.Find(id); it != removed_.end()) {
    kept.removed = true;
    kept.removed_generation = it->second.row.fuse_gen;
  }
  if (written_.Contains(id)) {
    kept.written = written_.Holds(id) ? Lifetime::Written::kHeld
                                      : Lifetime::Written::kNoFd;
  }
  if (Held<const BackingFile> file = open_files_.FileOf(id); file != nullptr) {
    kept.refs = file->refs;
  }
  return kept;
}

void DirCacheFS::NoteLifetime(InodeId id, LifetimeStep step, uint64_t arg) {
  ctx_.events->LifetimeChanged(ctx_, id, step, arg,
                               [&] { return LifetimeOf(id); });
}

std::optional<uint64_t> DirCacheFS::Lookups(Ino id) const {
  return lookups_.Counted(id);
}

void DirCacheFS::ForEachLookup(
    absl::FunctionRef<void(Ino, uint64_t)> each) const {
  // In nodeid order (a sorted copy), each count found by its key.
  const absl::flat_hash_map<Ino, uint64_t> &counts = lookups_.Counts();
  for (Ino id : SortedKeys(counts)) each(id, counts.find(id)->second);
}

void DirCacheFS::ForEachWritten(absl::FunctionRef<void(Ino, bool)> each) const {
  written_.ForEach(each);
}

void DirCacheFS::ForEachOpenForWrite(absl::FunctionRef<void(Ino)> each) const {
  for (int64_t id : holds_.Writing()) each(id);
}

void DirCacheFS::ForEachRemoved(absl::FunctionRef<void(Ino)> each) const {
  for (InodeId id : removed_.Ids()) each(id);
}

namespace {

Bookkeeping::SharedFile CountsOf(const BackingFile &file) {
  return {.refs = file.refs, .writable_refs = file.writable_refs};
}

}  // namespace

std::optional<Bookkeeping::SharedFile> DirCacheFS::SharedFileOf(Ino id) const {
  Held<const BackingFile> file = open_files_.FileOf(id);
  if (file == nullptr) return std::nullopt;
  return CountsOf(*file);
}

void DirCacheFS::ForEachSharedFile(
    absl::FunctionRef<void(Ino, const Bookkeeping::SharedFile &)> each) const {
  for (InodeId id : open_files_.Ids()) {
    each(id, CountsOf(*open_files_.FileOf(id)));
  }
}

void DirCacheFS::ForEachOpenFile(
    absl::FunctionRef<void(Ino, bool writable)> each) const {
  open_files_.ForEachOpen(
      [&](const OpenFile &open) { each(open.ino, open.writable); });
}

}  // namespace dcfs
