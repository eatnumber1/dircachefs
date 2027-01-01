// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a whole change of an xattr
// (harness_xattr_request.cc): the metadata cache, the backing filesystem, the
// caller and the reply. Each stub is the contract of the function that it is
// linked over: it checks what it is asked for, fails if the ghost
// (xattr_request_ghost.h) says so, and else changes the ghost. That SetXattr,
// RemoveXattr, ReadPhase3Xattr and RefreshAttrs keep theirs is proved beside
// (harness_xattr_change.cc, harness_xattr_refresh.cc,
// harness_refresh_attrs.cc).
#include <linux/capability.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/caller.h"
#include "fusewire/fuse_request.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

XattrRequestGhost g_request;

using FdRef = absl::optional_ref<const FileDescriptor>;
using Statements = absl::FunctionRef<absl::Status()>;

void CheckWhatIsKnownIsTrue() {
  const KnownOf &db = g_request.db;
  Known old = g_request.changed ? Known::kAfter : Known::kBefore;
  Check(db.xattr == Known::kNo || db.xattr == old || g_request.xattr_stays,
        "xattr-old");
  if (!g_request.other.empty()) {
    Check(db.other == Known::kNo || db.other == old || g_request.other_stays,
          "other-xattr-old");
  }
  Check(db.attributes == Known::kNo || db.attributes == old, "attributes-old");
}

namespace {

void Tell(bool holds, std::string_view name) { Check(holds, name.data()); }

// Whether no other xattr changes with it.
bool OtherStays() { return g_request.other_stays || g_request.other.empty(); }

void ThereIsAChange() {
  g_request.rows.change_unsynced = true;
  ObjectState &disk = g_request.on_disk;
  disk.change_unsynced = true;
  disk.current = false;
  disk.xattrs_old =
      Any(disk.xattrs_old,
          All(!g_request.xattr_stays, g_request.on_disk_says_xattr),
          All(!OtherStays(), g_request.on_disk_says_other));
}

// A commit: a power cut leaves it or, unless it is `durable`, what it might
// have left before.
void Committed(bool durable) {
  if (!g_request.has_rows) return;
  CheckTheInvariant();
  if (!durable && !Either("reaches-the-disk")) return;
  g_request.on_disk = TheObject();
  g_request.on_disk_says_xattr = g_request.db.xattr != Known::kNo;
  g_request.on_disk_says_other = g_request.db.other != Known::kNo;
}

// Whether what the database says, `known`, is another value than there is.
bool IsOld(Known known, bool stays) {
  if (known == Known::kNo || stays) return false;
  return known != (g_request.changed ? Known::kAfter : Known::kBefore);
}

}  // namespace

void RecordTheRefresh() {
  ObjectState &rows = g_request.rows;
  rows.row_links = rows.links;
  if (!rows.unseen && rows.links != 0) {
    g_request.db.attributes =
        g_request.changed ? Known::kAfter : Known::kBefore;
  }
  Committed(false);
}

ObjectState TheObject() {
  ObjectState object = g_request.rows;
  const KnownOf &db = g_request.db;
  object.known = db.attributes != Known::kNo;
  object.current = !IsOld(db.attributes, /*stays=*/false);
  object.xattrs_old = Any(IsOld(db.xattr, g_request.xattr_stays),
                          IsOld(db.other, OtherStays()));
  object.dirty = Any(object.dirty, g_request.dirty);
  object.in_flight = g_request.in_flight;
  object.about_to_change = g_request.in_flight && !g_request.asked;
  return object;
}

void AnyRowsOf(const ObjectState &object) {
  g_request.has_rows = true;
  g_request.rows = object;
  ObjectState &rows = g_request.rows;
  rows.to_be_deleted = All(object.links == 0, Either("to-be-deleted"));
  rows.change_unsynced = Either("change-unsynced");
  rows.store_unsynced = Either("store-unsynced");
  rows.unrecorded = All(object.open, !object.written, Either("unrecorded"));
  rows.row_links = Any64("row-links");
  rows.dirty = Either("dirty");
  rows.store_row = Either("store-row");
  rows.held = Either("held");
  rows.held_written = Either("held-written");
  ObjectState &disk = g_request.on_disk;
  disk = rows;
  disk.row = Either("disk-row");
  disk.known = Either("disk-known");
  disk.current = Either("disk-current");
  disk.row_links = Any64("disk-row-links");
  disk.xattrs_old = Either("disk-xattrs-old");
  disk.dirty = Either("disk-dirty");
  disk.store_row = Either("disk-store-row");
  disk.held = Either("disk-held");
  disk.held_written = Either("disk-held-written");
  g_request.on_disk_says_xattr = true;
  g_request.on_disk_says_other = true;
  AllClauses clauses;
  EachClause(TheObject(), clauses);
  EachClauseOnDisk(disk, clauses);
  // (The removal's row, until a sync point has it on the disk.)
  clauses(Any(object.row, !disk.row, disk.dirty), "removed-ones-old-row");
  Assume(clauses.hold());
}

void SyscallReturned() {
  if (g_request.changed) ThereIsAChange();
  CheckTheInvariant();
}

void CheckTheInvariant() {
  if (!g_request.has_rows) return;
  EachClause(TheObject(), Tell);
  EachClauseOnDisk(g_request.on_disk, Tell);
}

void CheckWhatIsNoted(bool noted) {
  if (!g_request.has_rows) return;
  ObjectState object = TheObject();
  Check(Any(!noted, object.dirty, object.store_row), "released-and-not-owed");
}

bool Fails(Step step) {
  if (g_request.failing != step) return false;
  g_request.failed = true;
  return true;
}

void CheckMayRun(InodeId id) {
  Check(id == kRequestInode, "statement-of-another");
  Check(!g_request.removed, "statement-of-a-removed-object");
  Check(!g_request.ended, "statement-after-the-end");
}

void CheckIsUnder(const Mutation &mutation) {
  CheckNames(mutation, kRequestInode);
}

namespace {

// A statement of phase 3: fails alone, or ends the transaction.
absl::Status CannotRecord() {
  if (g_request.ends) g_request.ended = true;
  return Cannot();
}

void CheckMayRecord(InodeId id) {
  CheckMayRun(id);
  Check(g_request.transactions > 0, "record-outside-the-transaction");
  Check(g_request.in_flight && g_request.succeeded, "record-too-early");
  Check(g_request.owns, "record-not-owned");
}

// Before each read of the backing filesystem in phase 3.
void CheckMayRead(InodeId id, FdRef fd) {
  Check(id == kRequestInode && !fd.has_value(), "read-of-another");
  Check(g_request.in_flight, "read-after-the-mutation");
  Check(g_request.transactions == 0, "read-in-a-transaction");
  Check(g_request.succeeded, "read-too-early");
}

// Before the syscall, whichever: what a power cut then leaves in the database
// is what it says now.
void CheckMayChange(const Credentials &caller, std::string_view name) {
  Check(!g_request.failed, "changed-after-a-failure");
  Check(caller.uid == g_request.caller, "changed-as-another");
  Check(name == g_request.name, "changed-another");
  Check(!g_request.asked, "a-second-change");
  Check(g_request.transactions == 0, "changed-in-a-transaction");
  g_request.asked = true;
}

void CheckTheSet(const Credentials &caller, std::string_view value, int flags) {
  Check(!g_request.remove, "set-for-a-remove");
  Check(value.data() == g_request.value.data() &&
            value.size() == g_request.value.size(),
        "value");
  Check(flags == g_request.flags, "flags");
  // Only for the access ACL is it asked.
  bool asked = g_request.name == kAccessAcl;
  bool holds = g_request.cap_fsetid || g_request.namespaced_cap_fsetid;
  Check(caller.cap_fsetid_wrt_inode == (asked && holds), "cap-fsetid");
}

absl::Status Changes() {
  g_request.succeeded =
      !Fails(Step::kSyscall) && !Fails(Step::kSyscallThatChanged);
  g_request.changed = !Fails(Step::kSyscall);
  SyscallReturned();
  if (!g_request.succeeded) return TheError();
  return absl::OkStatus();
}

// ... of an object that the cache has a row of: in the mutation, and with
// nothing known of what it changes.
void CheckUnknown(InodeId id, FdRef open_fd) {
  Check(id == kRequestInode && !g_request.removed, "changed-another");
  Check(open_fd.has_value() == g_request.open, "descriptor");
  const KnownOf &db = g_request.db;
  Check(g_request.derived || db.xattr == Known::kNo, "changed-though-known");
  Check(g_request.other.empty() || db.other == Known::kNo,
        "other-though-known");
  Check(db.attributes == Known::kNo, "attributes-though-known");
  Check(g_request.in_flight && g_request.dirty, "changed-not-dirty");
}

// dcfs's tables: the object's record as a removed one, and its open file, which
// begins with its FileDescriptor (the rest zero: no registration, no writer).
constexpr size_t kRestOfBackingFile = 124;
struct {
  InodeId id = kRequestInode;
  CachedAttr row;
  int fd = kRequestRemovedFd;
  uint32_t named = 0;
} g_removed_slot;
struct {
  InodeId id = kRequestInode;
  int fd = kRequestOpenFd;
  char rest[kRestOfBackingFile] = {};
} g_open_slot;
constexpr signed char kFull = 1;

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

using sqlite3::Durability;
absl::Status
AnyTransaction(sqlite3::Connection &, Statements, Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &, Statements body,
                            Durability) {
  CheckMayRun(kRequestInode);
  bool outermost = g_request.transactions == 0;
  if (outermost && Fails(Step::kBegin)) return Cannot();
  KnownOf before = g_request.db;
  uint64_t links_before = g_request.rows.row_links;
  ++g_request.transactions;
  absl::Status status = body();
  --g_request.transactions;
  if (g_request.ended) Check(!status.ok(), "ended-but-ok");
  if (outermost) g_request.ended = false;
  if (!status.ok()) {
    g_request.db = before;
    g_request.rows.row_links = links_before;
    return status;
  }
  if (!outermost) return absl::OkStatus();
  CheckWhatIsKnownIsTrue();
  if (Fails(Step::kCommit)) {
    g_request.db = before;
    g_request.rows.row_links = links_before;
    return Cannot();
  }
  Committed(false);
  return absl::OkStatus();
}

bool InATransaction(const sqlite3::Connection &) __asm__(
    "_ZNK7bedrock7sqlite310Connection13InTransactionEv");
bool InATransaction(const sqlite3::Connection &) {
  return g_request.transactions > 0 && !g_request.ended;
}

// absl::StatusOr<CachedAttr> as it lies in memory: an error has a value here
// too (io_stubs.cc, RawStat).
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
  // Any value, the padding too: a load of the time's second half takes some.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(absl::StatusCode::kOk);
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  std::construct_at(&raw.value.times, StatxTimeSet{});
  raw.value.valid = g_request.db.attributes != Known::kNo;
  bool old = g_request.row_is_old && !raw.value.valid;
  raw.value.st.st_mode = old ? g_request.old_mode : g_request.mode;
  raw.value.st.st_uid = old ? g_request.old_owner : g_request.owner;
  raw.value.st.st_gid = old ? g_request.old_group : g_request.group;
  if (Fails(Step::kNoRow)) raw.status = Inlined(absl::StatusCode::kNotFound);
  if (Fails(Step::kGetAttr)) raw.status = Inlined(kCannot);
  return raw;
}

RawBoolOr HasCapFsetid(const FuseRequest &, const ProcDir &) __asm__(
    "_ZNK4dcfs11FuseRequest18CallerHasCapFsetidERKNS_7ProcDirE");
RawBoolOr HasCapFsetid(const FuseRequest &, const ProcDir &) {
  bool fails = Fails(Step::kCapFsetid);
  return {Inlined(fails ? kCannot : absl::StatusCode::kOk),
          g_request.cap_fsetid};
}
RawBoolOr
HasNamespacedCapFsetid(const FuseRequest &, const ProcDir &, uid_t, gid_t) __asm__(
    "_ZNK4dcfs11FuseRequest32CallerHasNamespacedCapFsetidOverERKNS_7ProcDirEj"
    "j");
RawBoolOr HasNamespacedCapFsetid(const FuseRequest &, const ProcDir &,
                                 uid_t uid, gid_t gid) {
  Check(uid == g_request.owner && gid == g_request.group,
        "cap-fsetid-over-another");
  bool fails = Fails(Step::kNamespacedCapFsetid);
  return {Inlined(fails ? kCannot : absl::StatusCode::kOk),
          g_request.namespaced_cap_fsetid};
}

// The refusal of a stub (DirCacheFS::RefuseStub), which replies.
absl::Status
Refuse(void *absl_nonnull, FuseRequest &, InodeId id, std::string_view, int errnum) __asm__(
    "_ZN4dcfs10DirCacheFS10RefuseStubERNS_11FuseRequestElNSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEEi");
absl::Status Refuse(void *absl_nonnull, FuseRequest &, InodeId id,
                    std::string_view, int errnum) {
  Check(IsStub(id), "refused-no-stub");
  g_request.refused = true;
  ++g_request.replies;
  g_request.errnum = errnum;
  return absl::OkStatus();
}

// A find in dcfs's tables answers from the ghost: their hash is not run.
// (Found is an iterator of absl's table as it lies in memory: the control
// byte, whose sign says full, and the slot.)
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
  return {.control = &kFull, .slot = &g_removed_slot};
}
Found FindOpen(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11BackingFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindOpen(const void *absl_nonnull, const InodeId &id) {
  if (id != kRequestInode || !g_request.open) return {};
  return {.control = &kFull, .slot = &g_open_slot};
}

// The members of fusewire's Caller, linked over by name: this file opens no
// namespace of another project.
// Of the capability's removal alone: /proc is not read for another's.
bool IsShownWithoutAnywhere(const fusewire::Caller &, const ProcDir &, int) __asm__(
    "_ZNK8fusewire6Caller22IsShownWithoutAnywhereERKN4dcfs7ProcDirEi");
bool IsShownWithoutAnywhere(const fusewire::Caller &, const ProcDir &,
                            int capability) {
  Check(g_request.remove && g_request.name == kCapabilityXattr,
        "caller-looked-at");
  Check(capability == CAP_SETFCAP, "another-capability");
  return g_request.lacks_cap_setfcap;
}
bool IsShownInAChownOfNobodyNew(const fusewire::Caller &, const ProcDir &) __asm__(
    "_ZNK8fusewire6Caller26IsShownInAChownOfNobodyNewERKN4dcfs7ProcDirE");
bool IsShownInAChownOfNobodyNew(const fusewire::Caller &, const ProcDir &) {
  Check(g_request.remove && g_request.name == kCapabilityXattr,
        "caller-looked-at");
  return g_request.in_a_chown;
}

// NOLINTEND(misc-use-internal-linkage)

// (A stub is refused a change before its row is asked for.)
absl::StatusOr<SubvolumeRow> GetSubvolume(Context &, InodeId id) {
  Check(g_request.stub && IsStub(id), "row-of-a-stub");
  if (Fails(Step::kNoRow)) {
    return absl::Status(absl::StatusCode::kNotFound, "");
  }
  if (Fails(Step::kGetAttr)) return Cannot();
  SubvolumeRow row;
  row.attr.btime = absl::UnixEpoch();
  row.attr.times = StatxTimeSet{};
  return row;
}

// Phase 1, or nothing of it: durable before it returns, but where a dirty row
// is on the disk already.
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       Statements body, DirtyNeeds,
                                       std::span<const InodeId>) {
  Check(ids.size() == 1, "phase-1-inodes");
  CheckMayRun(ids[0]);
  Check(g_request.transactions == 0 && !g_request.in_flight, "phase-1-late");
  if (Fails(Step::kPhase1)) return Cannot();
  RETURN_IF_ERROR(body());
  g_request.dirty = true;
  g_request.in_flight = true;
  Committed(!g_request.on_disk.dirty);
  Mutation mutation(&ctx);
  mutation.ids_.emplace_back(ids[0], 1);
  return mutation;
}

// The xattr itself, with its other name.
absl::StatusOr<Mutation> BeginXattrChange(Context &ctx, InodeId id,
                                          std::string_view name) {
  Check(!g_request.derived && name == g_request.name, "phase-1-xattr");
  return BeginMutation(ctx, std::to_array({id}),
                       [] {
                         g_request.db = {.xattr = Known::kNo,
                                         .other = g_request.other.empty()
                                                      ? g_request.db.other
                                                      : Known::kNo,
                                         .attributes = Known::kNo};
                         return absl::OkStatus();
                       },
                       DirtyNeeds::kChanged, {});
}

// The xattrs that a change of something else changes.
absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &xattrs) {
  Check(g_request.derived, "phase-1-without-the-xattr");
  Check(xattrs.changed.size() == 1 && xattrs.changed[0] == g_request.other &&
            xattrs.removed.empty() && xattrs.forgotten != nullptr,
        "phase-1-side-effects");
  if (xattrs.forgotten != nullptr) {
    xattrs.forgotten->push_back(g_request.other);
  }
  return BeginMutation(ctx, std::to_array({id}),
                       [] {
                         g_request.db.other = Known::kNo;
                         g_request.db.attributes = Known::kNo;
                         return absl::OkStatus();
                       },
                       DirtyNeeds::kChanged, {});
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ctx_ = nullptr;
}
Mutation::~Mutation() {
  if (ctx_ != nullptr) End();
}
void Mutation::End() {
  g_request.in_flight = false;
  ids_.clear();
}
bool Mutation::Owns(InodeId id) const {
  Check(id == kRequestInode, "owner-of-another");
  return g_request.in_flight && g_request.owns;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// No such request looks for its interrupt: it is served to its end.
absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(false, "looks-for-an-interrupt");
  return absl::OkStatus();
}

// Phase 2.
absl::StatusOr<XattrReadBack> SetXattr(Context &, Request &,
                                       const Mutation &mutation,
                                       const Credentials &caller, InodeId id,
                                       std::string_view name,
                                       std::string_view value, int flags,
                                       FdRef open_fd) {
  CheckMayChange(caller, name);
  CheckTheSet(caller, value, flags);
  CheckUnknown(id, open_fd);
  CheckIsUnder(mutation);
  CheckWhatIsKnownIsTrue();
  RETURN_IF_ERROR(Changes());
  if (Fails(Step::kReadBack)) return XattrReadBack(TheError());
  if (g_request.after.gone != 0) return XattrReadBack(std::nullopt);
  return XattrReadBack(std::string(g_request.after.value.view()));
}

absl::Status RemoveXattr(Context &, Request &, const Mutation &mutation,
                         const Credentials &caller, InodeId id,
                         std::string_view name, FdRef open_fd) {
  CheckMayChange(caller, name);
  Check(g_request.remove, "remove-for-a-set");
  CheckUnknown(id, open_fd);
  CheckIsUnder(mutation);
  CheckWhatIsKnownIsTrue();
  return Changes();
}

// ... of a removed object.
absl::Status SetXattrFd(const Mutation &mutation, const Credentials &caller,
                        const FileDescriptor &fd, std::string_view name,
                        std::string_view value, int flags) {
  CheckMayChange(caller, name);
  CheckTheSet(caller, value, flags);
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  CheckIsUnder(mutation);
  return Changes();
}
absl::Status RemoveXattrFd(const Mutation &mutation, const Credentials &caller,
                           const FileDescriptor &fd, std::string_view name) {
  CheckMayChange(caller, name);
  Check(g_request.remove, "remove-for-a-set");
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  CheckIsUnder(mutation);
  return Changes();
}
absl::StatusOr<struct statx> StatFd(Context &, Request &,
                                    const FileDescriptor &fd) {
  g_request.ids_read = true;
  Check(g_request.removed && NumberOf(fd) == kRequestRemovedFd, "descriptor");
  if (Fails(Step::kStatRemoved)) return TheError();
  struct statx stx = {};
  stx.stx_mode = g_request.mode;
  stx.stx_uid = g_request.owner;
  stx.stx_gid = g_request.group;
  return stx;
}
co::Co<absl::StatusOr<struct statx>> CoStatFd(Context &ctx, Request &request,
                                              const FileDescriptor &fd) {
  co_return StatFd(ctx, request, fd);
}

absl::StatusOr<struct statx> ReadPhase3Attrs(Context &, Request &, InodeId id,
                                             FdRef fd) {
  CheckMayRead(id, fd);
  if (Fails(Step::kStatx)) return TheError();
  struct statx stx = {};
  stx.stx_ino = static_cast<uint64_t>(id);
  stx.stx_nlink = static_cast<uint32_t>(g_request.rows.links);
  return stx;
}

absl::StatusOr<std::optional<std::string>> ReadPhase3Xattr(
    Context &, Request &, InodeId id, std::string_view name, FdRef fd) {
  CheckMayRead(id, fd);
  Check(!g_request.other.empty() && name == g_request.other,
        "read-of-no-such-xattr");
  if (Fails(Step::kReadOther)) return TheError();
  if (g_request.other_after.gone != 0) return std::nullopt;
  return std::string(g_request.other_after.value.view());
}

namespace {

// A record of `name`, `present` as `value` or absent.
absl::Status Records(InodeId id, std::string_view name, bool present,
                     std::string_view value) {
  CheckMayRecord(id);
  bool is_other = !g_request.other.empty() && name == g_request.other;
  Check(is_other || (!g_request.derived && name == g_request.name),
        "record-of-another-xattr");
  Check(name != kCapabilityXattr || g_request.may_record_capability,
        "record-of-a-capability");
  if (Fails(is_other ? Step::kRecordOther : Step::kRecord)) {
    return CannotRecord();
  }
  const StoredXattr &now = is_other ? g_request.other_after : g_request.after;
  Check(present == (now.gone == 0), "recorded-as-read");
  Check(!present || value == now.value.view(), "recorded-as-read");
  (is_other ? g_request.db.other : g_request.db.xattr) = Known::kAfter;
  return absl::OkStatus();
}

}  // namespace

absl::Status CachedSetXattr(Context &, InodeId id, std::string_view name,
                            std::string_view value) {
  return Records(id, name, /*present=*/true, value);
}
absl::Status CachedRemoveXattr(Context &, InodeId id, std::string_view name) {
  return Records(id, name, /*present=*/false, {});
}
bool MayRecordCapability(const Context &, InodeId id, bool present,
                         CapabilityRecord record) {
  Check(id == kRequestInode && record == CapabilityRecord::kPhase3,
        "capability-of-another");
  Check(present == (g_request.after.gone == 0), "capability-present");
  return g_request.may_record_capability;
}

bool StatxTimesAreTimes(const struct statx &) { return true; }

absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayRecord(id);
  Check(stx.stx_ino == static_cast<uint64_t>(id), "attributes-of-another");
  if (Fails(Step::kRecordAttributes)) return CannotRecord();
  g_request.db.attributes = Known::kAfter;
  g_request.rows.row_links = g_request.rows.links;
  return absl::OkStatus();
}
absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  CheckMayRun(id);
  g_request.db.attributes = Known::kNo;
  return absl::OkStatus();
}

namespace {

// After a failed syscall.
absl::Status Refreshes(InodeId id) {
  CheckMayRun(id);
  Check(!g_request.in_flight && g_request.transactions == 0, "refresh-early");
  Check(g_request.asked, "refresh-for-nothing");
  if (g_request.refresh_fails) return Cannot();
  RecordTheRefresh();
  return absl::OkStatus();
}

}  // namespace

absl::Status RefreshAttrs(Context &, Request &, InodeId id,
                          struct statx *absl_nullable) {
  Check(!g_request.open, "refresh-by-handle");
  return Refreshes(id);
}
absl::Status RefreshAttrsFromFd(Context &, Request &, InodeId id,
                                const FileDescriptor &fd,
                                struct statx *absl_nullable) {
  Check(g_request.open && NumberOf(fd) == kRequestOpenFd, "descriptor");
  return Refreshes(id);
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  if (Fails(Step::kCaller)) return TheError();
  Credentials caller = {.uid = g_request.caller,
                        .gid = g_request.caller,
                        .groups = {},
                        .capabilities = {}};
  if (g_request.admin) caller.capabilities.Add(CAP_SYS_ADMIN);
  return caller;
}

// What the reply says is so when it is sent.
absl::Status FuseRequest::ReplyErrno(int errnum) {
  Check(g_request.replies == 0, "a-second-reply");
  Check(!g_request.in_flight && g_request.transactions == 0, "reply-too-early");
  Check(!g_request.changed || g_request.dropped, "reply-before-the-drop");
  ++g_request.replies;
  g_request.errnum = errnum;
  if (Fails(Step::kReply)) return TheError();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
