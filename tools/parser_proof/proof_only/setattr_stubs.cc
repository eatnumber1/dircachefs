// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a whole SETATTR (harness_setattr.cc): what
// it calls that a SETXATTR does not, and what it asks more of than
// xattr_request_stubs.cc says, over which this is linked. Each stub is the
// contract of the function that it is linked over: it checks what it is asked
// for, fails if the ghosts (xattr_request_ghost.h, setattr_ghost.h) say so, and
// else changes them.
#include <linux/capability.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/caller.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_slot.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/setattr_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

SetattrGhost g_setattr;
RemovedSlot g_removed_record;
void *absl_nullable g_open_record = nullptr;

using FdRef = absl::optional_ref<const FileDescriptor>;

namespace {

// What a statx says now.
struct statx StatxNow() {
  const Attributes &now =
      g_request.changed ? g_setattr.after : g_setattr.before;
  struct statx stx = {};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_ino = static_cast<uint64_t>(kRequestInode);
  stx.stx_mode = static_cast<uint16_t>(now.mode);
  stx.stx_uid = now.owner;
  stx.stx_gid = now.group;
  stx.stx_nlink = now.links;
  stx.stx_size = now.size;
  stx.stx_atime.tv_sec = kReadAt;
  stx.stx_mtime.tv_sec = kModifiedAt;
  stx.stx_ctime.tv_sec = kChangedBefore;
  if (g_request.asked && g_setattr.changed_first) {
    stx.stx_ctime.tv_sec = kChangedFirst;
  }
  if (g_request.changed) stx.stx_ctime.tv_sec = kChangedAfter;
  if (g_setattr.no_times) stx.stx_mtime.tv_nsec = kNoNanoseconds;
  return stx;
}

// Before the change: a read of whose the object is, where the row does not say
// it and the caller's rights over it are asked.
absl::StatusOr<struct statx> ReadsTheOwner() {
  Check(!g_request.failed, "read-after-a-failure");
  Check(!g_request.in_flight && g_request.transactions == 0, "stat-early");
  Check(g_request.db.attributes == Known::kNo &&
            (g_setattr.kill_priv || g_setattr.runs_a_chown),
        "owner-read-for-nothing");
  if (Fails(Step::kReadOwner)) return TheError();
  return StatxNow();
}

// A read for the reply that fails.
absl::Status Unread(absl::Status failed) {
  g_setattr.unread = Inlined(failed);
  return failed;
}

// The backing filesystem's statx after a change, for the reply.
struct statx ReadsAfter() {
  Check(g_request.succeeded, "read-too-early");
  g_setattr.read_after = true;
  return StatxNow();
}

// Before the syscall, by a path or through a removed object's descriptor.
void CheckIsAsked(const Credentials &caller, const AttrUpdate &update,
                  NamespacedCapabilitiesOver in_own_namespace) {
  Check(!g_request.failed, "changed-after-a-failure");
  Check(!g_request.asked, "a-second-change");
  Check(g_request.transactions == 0, "changed-in-a-transaction");
  Check(caller.uid == g_request.caller && caller.gid == g_request.caller,
        "changed-as-another");
  const SetattrRequest &asked = *g_setattr.request;
  const SetattrRequest &told = update.request;
  const AttrChanges &set = asked.changes;
  Check(told.changes.mode == set.mode && told.changes.uid == set.uid &&
            told.changes.gid == set.gid && told.changes.size == set.size &&
            told.changes.atime == set.atime &&
            told.changes.mtime == set.mtime &&
            told.changes.atime_now == set.atime_now &&
            told.changes.mtime_now == set.mtime_now &&
            told.changes.kill_suidgid == set.kill_suidgid &&
            told.changes.unnamed_bits == set.unnamed_bits,
        "changes");
  Check(told.mode == asked.mode && told.uid == asked.uid &&
            told.gid == asked.gid && told.size == asked.size &&
            told.atime == asked.atime && told.atimensec == asked.atimensec &&
            told.mtime == asked.mtime && told.mtimensec == asked.mtimensec &&
            told.fh.has_value() == asked.fh.has_value(),
        "values");
  Check(update.kill_priv == g_setattr.kill_priv, "kill-priv");
  Check(update.remove_capability == g_setattr.remove_capability,
        "remove-capability");
  Check(update.filesystem_checks_caller == g_setattr.server_checks,
        "who-checks-the-caller");
  Check(update.truncates_by_path == g_setattr.truncates_by_path,
        "how-truncated");
  Check(update.writer.has_value() == g_setattr.through_the_writers &&
            (!update.writer.has_value() ||
             NumberOf(*update.writer) == kRequestWriteFd),
        "truncated-through-another");
  bool holds = g_request.cap_fsetid || g_request.namespaced_cap_fsetid;
  Check(caller.cap_fsetid_wrt_inode == (g_setattr.runs_a_chown && holds),
        "cap-fsetid-of-a-chown");
  Check(caller.cap_fsetid_over_inode ==
            (g_setattr.kill_priv && g_request.namespaced_cap_fsetid),
        "cap-fsetid-of-a-write");
  Check(caller.lacks_cap_fowner ==
            (g_setattr.runs_a_chown && g_request.caller == 0 &&
             g_setattr.shown_without_cap_fowner),
        "cap-fowner");
  Check(in_own_namespace(g_setattr.before.owner, g_setattr.before.group)
                .ToKernel() == g_setattr.over_the_inode.ToKernel(),
        "own-namespace");
  g_request.asked = true;
}

// An earlier step than the one that sets the times may have moved the ctime.
absl::Status Changes(std::optional<StatxTimeSet> *absl_nullable times_before) {
  Check(times_before != nullptr, "no-times-before");
  if (g_setattr.changed_first) {
    *times_before = {.atime = absl::FromUnixSeconds(kReadAt),
                     .mtime = absl::FromUnixSeconds(kModifiedAt),
                     .ctime = absl::FromUnixSeconds(kChangedFirst)};
  }
  g_request.succeeded =
      !Fails(Step::kSyscall) && !Fails(Step::kSyscallThatChanged);
  g_request.changed = !Fails(Step::kSyscall);
  SyscallReturned();
  if (!g_request.succeeded) return TheError();
  return absl::OkStatus();
}

constexpr signed char kFull = 1;

// Before each read of the backing filesystem in phase 3.
void CheckReadsBack(InodeId id, FdRef fd) {
  Check(id == kRequestInode, "read-of-another");
  Check(fd.has_value() == g_request.open &&
            (!fd.has_value() || NumberOf(*fd) == kRequestOpenFd),
        "descriptor");
  Check(g_request.in_flight, "read-after-the-mutation");
  Check(g_request.transactions == 0, "read-in-a-transaction");
  Check(g_request.succeeded, "read-too-early");
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// absl::StatusOr<CachedAttr> as it lies in memory (xattr_request_stubs.cc).
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): TheRow sets it.
struct RawAttr {
  uintptr_t status;
  CachedAttr value;
};
RawAttr TheRow(Context &,
               InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr TheRow(Context &, InodeId id) {
  CheckMayRun(id);
  RawAttr raw;
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(absl::StatusCode::kOk);
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  bool after = g_request.db.attributes == Known::kAfter;
  std::construct_at(
      &raw.value.times,
      StatxTimeSet{
          .atime = absl::FromUnixSeconds(g_setattr.stamp_dropped ? 0 : kStamp),
          .mtime = absl::FromUnixSeconds(kModifiedAt),
          .ctime =
              absl::FromUnixSeconds(after ? kChangedAfter : kChangedBefore)});
  raw.value.valid = g_request.db.attributes != Known::kNo;
  // (The last that was recorded, before the request.)
  bool old = !raw.value.valid && !g_request.in_flight && !g_request.asked;
  const Attributes &before = old ? g_setattr.last_recorded : g_setattr.before;
  const Attributes &row = after ? g_setattr.after : before;
  raw.value.st.st_mode = row.mode;
  raw.value.st.st_uid = row.owner;
  raw.value.st.st_gid = row.group;
  raw.value.st.st_nlink = row.links;
  raw.value.st.st_size = static_cast<off_t>(row.size);
  if (Fails(Step::kNoRow)) raw.status = Inlined(absl::StatusCode::kNotFound);
  if (Fails(Step::kGetAttr)) raw.status = Inlined(kCannot);
  if (g_request.asked && g_setattr.row_then == RowThen::kGone) {
    raw.status = Inlined(absl::StatusCode::kNotFound);
  }
  if (g_request.asked && g_setattr.row_then == RowThen::kUnread) {
    raw.status = Inlined(kCannot);
  }
  return raw;
}

// (Found: xattr_request_stubs.cc.)
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
Found FindRemoved(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11RemovedFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindRemoved(const void *absl_nonnull, const InodeId &id) {
  if (id != kRequestInode || !g_request.removed) return {};
  return {.control = &kFull, .slot = &g_removed_record};
}
Found FindOpen(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs4HeldINS4_11BackingFileEEEEEJEE4find"
    "IlEENS9_8iteratorERKl");
Found FindOpen(const void *absl_nonnull, const InodeId &id) {
  if (id != kRequestInode || !g_request.open) return {};
  return {.control = &kFull, .slot = g_open_record};
}

bool OwnerMayChange(const void *absl_nonnull, Request &, const CachedAttr &) __asm__(
    "_ZNK4dcfs10DirCacheFS21OwnerMayShowOtherwiseERNS_7RequestERKNS_10Cached"
    "AttrE");
bool OwnerMayChange(const void *absl_nonnull, Request &, const CachedAttr &) {
  return g_setattr.owner_may_change;
}

// Warnings, on which nothing depends.
void LogBadTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) __asm__(
    "_ZN4dcfs10DirCacheFS11LogBadTimesElRKNS_9ReplyAttrE");
void LogBadTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) {}

// The real one (dcfs/time_convert.cc), but for the text of its error.
absl::StatusOr<absl::Time> TimeOf(const struct timespec &ts) __asm__(
    "_ZN4dcfs12FromTimespecERK8timespec");
absl::StatusOr<absl::Time> TimeOf(const struct timespec &ts) {
  if (ts.tv_nsec < 0 || ts.tv_nsec >= int64_t{kNoNanoseconds}) {
    return absl::Status(absl::StatusCode::kInvalidArgument, "");
  }
  return absl::FromUnixSeconds(ts.tv_sec) + absl::Nanoseconds(ts.tv_nsec);
}

// The members of fusewire's Caller, linked over by name: this file opens no
// namespace of another project.
bool IsShownInAChownOfNobodyNew(const fusewire::Caller &, const ProcDir &) __asm__(
    "_ZNK8fusewire6Caller26IsShownInAChownOfNobodyNewERKN4dcfs7ProcDirE");
bool IsShownInAChownOfNobodyNew(const fusewire::Caller &, const ProcDir &) {
  Check(g_setattr.may_ask_for_a_chown, "caller-looked-at");
  return g_request.in_a_chown;
}
bool IsShownWithout(
    const fusewire::Caller &, const ProcDir &, int, uid_t,
    gid_t) __asm__("_ZNK8fusewire6Caller14IsShownWithoutERKN4dcfs7ProcDirEijj");
bool IsShownWithout(const fusewire::Caller &, const ProcDir &, int capability,
                    uid_t file_uid, gid_t file_gid) {
  Check(capability == CAP_FOWNER, "another-capability");
  Check(
      file_uid == g_setattr.before.owner && file_gid == g_setattr.before.group,
      "cap-fowner-over-another");
  return g_setattr.shown_without_cap_fowner;
}
bedrock::CapabilitySet
ModeCapabilitiesOver(const fusewire::Caller &, const ProcDir &, uid_t, gid_t) __asm__(
    "_ZNK8fusewire6Caller20ModeCapabilitiesOverERKN4dcfs7ProcDirEjj");
bedrock::CapabilitySet ModeCapabilitiesOver(const fusewire::Caller &,
                                            const ProcDir &, uid_t file_uid,
                                            gid_t file_gid) {
  Check(
      file_uid == g_setattr.before.owner && file_gid == g_setattr.before.group,
      "capabilities-over-another");
  return g_setattr.over_the_inode;
}

// NOLINTEND(misc-use-internal-linkage)
// (By a limit of its own: harness_log_limits.cc.)
bool MayWarnUncached(Context &) { return true; }
void AnswerUnrecorded(Context &, InodeId, std::string_view,
                      const absl::Status &) {}

// Phase 1. The names that the change may give any value are forgotten; those
// that it can only take away too, unless the cache holds them absent.
absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &xattrs) {
  // (Another request may learn it until here.)
  ctx.owner_is_mapped[id] = true;
  return BeginMutation(ctx, std::to_array({id}), [&] {
    for (std::string_view name : xattrs.changed) {
      Check(name == kAccessAcl, "phase-1-of-another-xattr");
      g_request.db.other = Known::kNo;
      xattrs.forgotten->push_back(name);
    }
    for (std::string_view name : xattrs.removed) {
      Check(name == kCapabilityXattr, "phase-1-of-another-xattr");
      if (g_setattr.capability_absent) continue;
      g_request.db.xattr = Known::kNo;
      xattrs.forgotten->push_back(name);
    }
    g_request.db.attributes = Known::kNo;
    return absl::OkStatus();
  });
}
absl::StatusOr<Mutation> BeginAtimeSet(Context &ctx, InodeId id,
                                       const SideEffectXattrs &xattrs) {
  ASSIGN_OR_RETURN(Mutation mutation, BeginAttrChange(ctx, id, xattrs));
  g_setattr.stamp_dropped = true;
  return mutation;
}
absl::Status RestoreAtimeStamp(Context &, InodeId id, absl::Time stamp) {
  CheckMayRun(id);
  Check(g_setattr.stamp_dropped, "restored-not-dropped");
  Check(g_request.db.attributes == Known::kNo, "restored-over-a-record");
  Check(stamp == absl::FromUnixSeconds(kStamp), "restored-another-time");
  g_setattr.stamp_dropped = false;
  return absl::OkStatus();
}

// Phase 2.
absl::Status SetAttr(Context &, Request &, const Mutation &mutation,
                     const Credentials &caller, InodeId id,
                     const AttrUpdate &update,
                     NamespacedCapabilitiesOver in_own_namespace,
                     std::optional<StatxTimeSet> *absl_nullable times_before) {
  CheckIsAsked(caller, update, in_own_namespace);
  Check(id == kRequestInode && !g_request.removed, "changed-another");
  Check(g_request.in_flight && g_request.dirty, "changed-not-dirty");
  // What a power cut leaves, once the syscall changed it.
  const KnownOf &db = g_request.db;
  Check(g_request.xattr_stays || db.xattr == Known::kNo,
        "changed-though-known");
  Check(g_request.other_stays || db.other == Known::kNo, "other-though-known");
  Check(db.attributes == Known::kNo, "attributes-though-known");
  CheckWhatIsKnownIsTrue();
  CheckIsUnder(mutation);
  return Changes(times_before);
}
absl::Status SetAttrFd(
    const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &fd, const AttrUpdate &update,
    NamespacedCapabilitiesOver in_own_namespace,
    std::optional<StatxTimeSet> *absl_nullable times_before) {
  CheckIsAsked(caller, update, in_own_namespace);
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  CheckIsUnder(mutation);
  return Changes(times_before);
}

absl::StatusOr<struct statx> StatFd(Context &, Request &,
                                    const FileDescriptor &fd) {
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  if (Fails(Step::kStatRemoved)) return TheError();
  if (g_request.asked && g_setattr.stat_then_fails) return TheError();
  if (g_request.succeeded) return ReadsAfter();
  return StatxNow();
}
co::Co<absl::StatusOr<struct statx>> CoStatFd(Context &ctx, Request &request,
                                              const FileDescriptor &fd) {
  co_return StatFd(ctx, request, fd);
}

absl::StatusOr<struct statx> StatNode(Context &, Request &, InodeId id) {
  Check(id == kRequestInode && !g_request.removed, "stat-of-another");
  if (!g_request.asked) return ReadsTheOwner();
  Check(!g_request.in_flight, "stat-early");
  if (!g_request.succeeded) {
    if (g_setattr.stat_then_fails) return TheError();
    return StatxNow();
  }
  // For the reply.
  if (g_setattr.refresh == Refresh::kUnread) return Unread(TheError());
  return ReadsAfter();
}
absl::StatusOr<struct statx> ReadAttrsFromFd(Context &, Request &, InodeId id,
                                             const FileDescriptor &fd) {
  Check(id == kRequestInode && g_request.open && NumberOf(fd) == kRequestOpenFd,
        "descriptor");
  if (!g_request.asked) return ReadsTheOwner();
  Check(!g_request.in_flight, "stat-early");
  if (g_setattr.refresh != Refresh::kWorks) return Unread(TheError());
  return ReadsAfter();
}

// Phase 3.
absl::StatusOr<struct statx> ReadPhase3Attrs(Context &, Request &, InodeId id,
                                             FdRef fd) {
  CheckReadsBack(id, fd);
  if (Fails(Step::kStatx)) return TheError();
  return ReadsAfter();
}
absl::StatusOr<std::optional<std::string>> ReadPhase3Xattr(
    Context &, Request &, InodeId id, std::string_view name, FdRef fd) {
  CheckReadsBack(id, fd);
  bool is_other = name == kAccessAcl;
  Check(is_other || name == kCapabilityXattr, "read-of-no-such-xattr");
  if (Fails(is_other ? Step::kReadOther : Step::kReadBack)) return TheError();
  const StoredXattr &now = is_other ? g_request.other_after : g_request.after;
  if (now.gone != 0) return std::nullopt;
  return std::string(now.value.view());
}
bool StatxTimesAreTimes(const struct statx &) { return !g_setattr.no_times; }
absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayRun(id);
  Check(g_request.transactions > 0, "record-outside-the-transaction");
  Check(g_request.in_flight && g_request.succeeded, "record-too-early");
  Check(g_request.owns, "record-not-owned");
  Check(stx.stx_ctime.tv_sec == kChangedAfter, "record-of-another-time");
  if (Fails(Step::kRecordAttributes)) {
    if (g_request.ends) g_request.ended = true;
    return Cannot();
  }
  // A time that is no time leaves them unknown.
  g_request.db.attributes = g_setattr.no_times ? Known::kNo : Known::kAfter;
  if (!g_setattr.no_times) g_request.rows.row_links = g_request.rows.links;
  return absl::OkStatus();
}

// The record of what was read for the reply.
absl::Status FillAttrsFromStatx(Context &, InodeId id, CacheFill,
                                const struct statx &) {
  CheckMayRun(id);
  Check(!g_request.in_flight && g_request.transactions == 0, "refresh-early");
  if (!g_request.asked) {
    if (!g_setattr.no_times) RecordTheRefresh();
    return absl::OkStatus();
  }
  if (g_setattr.refresh == Refresh::kUnrecorded) return Cannot();
  if (g_request.open || g_setattr.no_times) return absl::OkStatus();
  RecordTheRefresh();
  return absl::OkStatus();
}

// A refresh, of what a syscall that failed left.
absl::Status RefreshAttrs(Context &, Request &, InodeId id,
                          struct statx *absl_nullable fetched) {
  CheckMayRun(id);
  Check(!g_request.in_flight && g_request.transactions == 0, "refresh-early");
  if (!g_request.asked) {
    ASSIGN_OR_RETURN(struct statx now, ReadsTheOwner());
    if (fetched != nullptr) *fetched = now;
    if (!g_setattr.no_times) RecordTheRefresh();
    return absl::OkStatus();
  }
  if (g_setattr.refresh == Refresh::kUnread) return Unread(Cannot());
  if (fetched != nullptr) *fetched = ReadsAfter();
  if (g_setattr.refresh == Refresh::kUnrecorded) return Cannot();
  if (g_request.open || g_setattr.no_times) return absl::OkStatus();
  RecordTheRefresh();
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
// What the reply says is so when it is sent, and for as long as the kernel may
// keep it.
absl::Status FuseRequest::ReplyAttr(const struct stat &attr,
                                    absl::Duration timeout) {
  Check(g_request.replies == 0, "a-second-reply");
  Check(!g_request.in_flight && g_request.transactions == 0, "reply-too-early");
  Check(g_request.succeeded, "reply-of-no-change");
  bool kept = timeout > absl::ZeroDuration();
  Check(!kept || g_setattr.read_after, "kept-though-unread");
  bool may_change = g_request.removed || g_setattr.no_times ||
                    g_setattr.unseen || g_setattr.owner_may_change;
  Check(!kept || !may_change, "kept-though-it-may-change");
  Check(kept || may_change || !g_setattr.read_after, "not-kept");
  const Attributes &now =
      g_setattr.read_after ? g_setattr.after : g_setattr.before;
  Check(attr.st_mode == now.mode && attr.st_uid == now.owner &&
            attr.st_gid == now.group && attr.st_nlink == now.links &&
            std::cmp_equal(attr.st_size, now.size),
        "reply-old");
  if (g_setattr.read_after) {
    // A directory's is the later one that dcfs keeps, unless it was set.
    bool stamped = S_ISDIR(now.mode) && !g_setattr.request->changes.atime &&
                   !g_setattr.no_times;
    Check(attr.st_ctim.tv_sec == kChangedAfter, "reply-old");
    Check(attr.st_atim.tv_sec == (stamped ? kStamp : kReadAt),
          "reply-of-another-access-time");
  }
  ++g_request.replies;
  if (Fails(Step::kReply)) return TheError();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
