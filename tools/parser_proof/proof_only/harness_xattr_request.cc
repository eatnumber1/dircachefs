// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whole requests: SETXATTR and REMOVEXATTR (dcfs/dir_cache_fs_attributes.cc:
// Setxattr and Removexattr, as they are, with BeginChangeOfXattr,
// AttrChangePhase3 and what they call there, and RecordPhase3Xattr and
// RecordPhase3Attrs), for crux-llvm, over the stubs of the database, the
// backing filesystem and the reply (xattr_request_stubs.cc).
//
// Proved, for the access ACL, on a filesystem that shows it under one name or
// two, the capability, an xattr that the server derives, and any other; for a
// file that is open in dcfs or not, one that was written and closed, one that a
// dead mount may write, one whose last name went behind dcfs, a removed object
// and a stub; and for a failure of any one step, and of the refresh that
// follows a failed syscall:
// - at each commit, when the syscall is made, and at the end, the database says
//   of the xattr, of the one that changes with it and of the attributes what
//   the backing filesystem has, or nothing, also where a syscall that failed
//   changed them; no other xattr's record is touched;
// - the syscall is made once, as the caller, with what was asked, and through
//   the descriptor that dcfs has, and not at all once a step before it failed;
//   for the access ACL with CAP_FSETID exactly if the caller holds it over the
//   object's owner and group;
// - the caller is told of a change exactly if the syscall said that there was
//   one, and else the error of the step that failed: what phase 3 cannot read
//   or record is no error; nothing looks for the request's interrupt;
// - the kernel's attributes are dropped after any change, before the reply;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the object, of the database and of what a power cut leaves
//   of it, when the syscall returns, and at each commit; and what is noted of a
//   written file for its last FORGET has no store before it that its row does
//   not owe;
// - where nothing fails and no other change overlaps, all that may be recorded
//   is, as it was read back; where another overlaps, nothing;
// - a removal of the capability that is the kernel's own (its caller lacks
//   CAP_SETFCAP, or is in a chown of nobody new) is answered EOPNOTSUPP, or the
//   error of the step that failed, and nothing is changed or forgotten;
// - on NFS (ON_NFS), all this of an object whose attributes the server may
//   still change (HiddenFiles::IsSuspect) too: the attributes are not recorded,
//   and the xattrs are;
// - of a removed object nothing is asked of the database, nor of a stub, which
//   is refused;
// - the owner of a removed object is read only to set the access ACL, and to
//   see whose removal of the capability it is.
//
// Whether a record may be made is decided in dcfs/backing.cc, which runs here
// as it is: the planted mistakes of that are harness_xattr_record.cc's, but for
// the attributes', which are xattr_remove_acl's.
//
// Assumed: beside the invariant, that a row which the disk still has of a
// removed object is dirty there ("removed-ones-old-row" in
// xattr_request_stubs.cc). That is change-not-owed, of an object whose removal
// is not synced yet: with its removal synced the disk has no such row.
//
// Not covered: a step that fails where another change overlaps, where a dead
// mount may write, where the caller holds CAP_FSETID, or where the filesystem
// stores none of what is set (or still has what is removed); a file open for
// writing (its attributes' record, and what NoteXattrRemoved keeps); that the
// record of the capability may be one that a store unseen took away; two
// failures but for the refresh; how a stub is refused (RefuseStub); what the
// database does with a phase 1 (metadata_cache.cc: BeginXattrChange,
// BeginAttrChange); a commit that fails but is durable; values of other lengths
// (kLong, kLonger); what is logged.

#include <asm-generic/errno.h>

#include <cerrno>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/noted_opens.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

#ifdef ON_NFS
#include "tools/parser_proof/suspect_ghost.h"
#endif

namespace dcfs {
namespace {

// The run takes one of these (REMOVE), and of the names (NAME): the cases of
// all in one run take crux far longer than apart.
#ifdef REMOVE
constexpr bool kRemove = true;
#else
constexpr bool kRemove = false;
#endif

enum class Name { kAcl, kAclOfTwoNames, kCapability, kDerived, kOther };
constexpr Name kName = NAME;
enum class Object {
  kClosed,
  kOpen,
  kWritten,
  kDeadHeld,
  // The server may still change its attributes (HiddenFiles::IsSuspect), which
  // is on NFS alone. A change of its xattrs is seen.
  kSuspect,
  // Its last name went behind dcfs, which has not seen that.
  kUnlinked,
  kRemoved,
  kStub
};

// Whether the run takes any rows of the object, and looks at the invariant: a
// planted mistake that is found without them need not (crux takes many times as
// long where a check fails).
#ifdef PLANTED
constexpr bool kTellsOfRows = false;
#else
constexpr bool kTellsOfRows = true;
#endif

// The object that something else than this mount may change.
#ifdef ON_NFS
constexpr Object kOfAnother = Object::kSuspect;
#else
constexpr Object kOfAnother = Object::kDeadHeld;
#endif

struct Case {
  Object object = Object::kClosed;
  Step failing = Step::kNone;
  bool refresh_fails = false;
  bool ends = false;
  bool owns = true;
  bool may_record_capability = true;
  bool gone = kRemove;
  bool cap_fsetid = false;
  bool namespaced_cap_fsetid = false;
  bool lacks_cap_setfcap = false;
  bool in_a_chown = false;
  // The row's attributes are unknown, though nobody has it open; or known, of a
  // file that is open for reading with no record of that
  // (FileHolds::HoldForReading).
  bool other_attributes = false;
  // The database says nothing of the xattrs.
  bool unknown_xattrs = false;
};

bool IsTheKernelsOwn(const Case &c) {
  return c.lacks_cap_setfcap || c.in_a_chown;
}

constexpr std::string_view kSecondName = "trusted.SGI_ACL_FILE";
constexpr XattrNames kTwoNames[] = {{.name = kAccessAcl, .other = kSecondName}};
constexpr InodeId kStub = -5;

std::string_view NameOf(Name name) {
  switch (name) {
    case Name::kAcl:
    case Name::kAclOfTwoNames:
      return kAccessAcl;
    case Name::kCapability:
      return kCapabilityXattr;
    case Name::kDerived:
      return "system.nfs4_acl";
    case Name::kOther:
      return "user.name";
  }
}

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    Check(static_cast<InodeId>(ino) == kRequestInode, "drop-of-another");
    // Dropped before what follows is recorded, the kernel could be given the
    // old attributes again; after a failure nothing is.
    Check(g_request.asked && g_request.transactions == 0, "drop-early");
    Check(!g_request.in_flight || !g_request.succeeded, "drop-early");
    g_request.dropped = true;
    if (g_request.failing == Step::kDrop) return AnyErrno();
    return absl::OkStatus();
  }
};

// Whether somebody may store to it with no request.
bool IsUnseen(Object object) {
  return object == Object::kOpen || object == Object::kWritten ||
         object == Object::kDeadHeld || object == Object::kSuspect;
}
// Whether the database may have its attributes.
bool MayBeKnown(Object object) {
  return !IsUnseen(object) && object != Object::kUnlinked;
}

ObjectState TheObjectOf(Object object) {
  bool removed = object == Object::kRemoved;
  return {.links = removed || object == Object::kUnlinked ? 0U : 1U,
          .open = object == Object::kOpen,
          .written = object == Object::kWritten,
          .unseen = IsUnseen(object),
          .row = !removed};
}

void AnObject(const Case &c, const ShortBytes &value) {
  g_request = {};
  g_request.remove = kRemove;
  g_request.name = NameOf(kName);
  if (kName == Name::kAclOfTwoNames) g_request.other = kSecondName;
  if (kName == Name::kDerived) g_request.other = kAccessAcl;
  g_request.derived = kName == Name::kDerived;
  g_request.value = value.view();
  g_request.flags = static_cast<int>(Any32("flags"));
  g_request.failing = c.failing;
  g_request.error = AnyError();
  g_request.refresh_fails = c.refresh_fails;
  g_request.ends = c.ends;
  g_request.open = c.object == Object::kOpen;
  g_request.removed = c.object == Object::kRemoved;
  g_request.owns = c.owns;
  g_request.may_record_capability = c.may_record_capability;
  g_request.cap_fsetid = c.cap_fsetid;
  g_request.namespaced_cap_fsetid = c.namespaced_cap_fsetid;
  g_request.lacks_cap_setfcap = c.lacks_cap_setfcap;
  g_request.in_a_chown = c.in_a_chown;
  g_request.mode = static_cast<uint16_t>(Any32("mode"));
  g_request.owner = Any32("owner");
  g_request.group = Any32("group");
  g_request.row_is_old = true;
  g_request.old_mode = static_cast<uint16_t>(Any32("old-mode"));
  g_request.old_owner = Any32("old-owner");
  g_request.old_group = Any32("old-group");
  // (Of a removed object the database has nothing, nor of a derived xattr.)
  if (g_request.removed) {
    g_request.db = {
        .xattr = Known::kNo, .other = Known::kNo, .attributes = Known::kNo};
  }
  if (g_request.derived) g_request.db.xattr = Known::kNo;
  if (MayBeKnown(c.object) == c.other_attributes) {
    g_request.db.attributes = Known::kNo;
  }
  if (c.unknown_xattrs) g_request.db.xattr = g_request.db.other = Known::kNo;
  // (The backing filesystem may store another value than it is given, or none.)
  bool none = kRemove || c.gone;
  g_request.after = {.name = {},
                     .value = AnyLongValue(none ? 0 : kLong),
                     .gone = none ? 1U : 0U};
  g_request.other_after = {.name = {},
                           .value = AnyLongValue(c.gone ? 0 : kLonger),
                           .gone = c.gone ? 1U : 0U};
  ObjectState object = TheObjectOf(c.object);
  // (What decides whether its attributes are recorded.)
  g_request.rows.links = object.links;
  if (kTellsOfRows && c.object != Object::kStub) AnyRowsOf(object);
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  // (That there are such rows is all that these ask of them.)
  g_request.has_rows = false;
#endif
}

// The error of the step that failed, for the caller.
void CheckError(const Case &c, const absl::Status &answer) {
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  int error = CarriedErrno(answer);
  switch (c.failing) {
    case Step::kNoRow:
      Check(error == ESTALE, "error");
      return;
    case Step::kCaller:
    case Step::kReadOwner:
    case Step::kStatRemoved:
    case Step::kSyscall:
    case Step::kSyscallThatChanged:
    case Step::kReply:
      Check(error == g_request.error, "error");
      return;
    case Step::kGetAttr:
    case Step::kCapFsetid:
    case Step::kNamespacedCapFsetid:
    case Step::kPhase1:
      Check(absl::IsInternal(answer), "error");
      return;
    case Step::kNone:
    case Step::kReadBack:
    case Step::kStatx:
    case Step::kReadOther:
    case Step::kBegin:
    case Step::kRecord:
    case Step::kRecordAttributes:
    case Step::kRecordOther:
    case Step::kCommit:
    case Step::kDrop:
      Check(false, "error-of-no-step");
  }
}

// The kernel then sends the change that its removal was for.
void CheckTheKernelsOwn(const Case &c, const absl::Status &answer) {
  Check(!g_request.asked && !g_request.dirty, "removed-for-the-kernel");
  bool removed = c.object == Object::kRemoved;
  bool known = !removed && MayBeKnown(c.object);
  Check(g_request.db.xattr == (removed ? Known::kNo : Known::kBefore) &&
            g_request.db.attributes == (known ? Known::kBefore : Known::kNo),
        "forgotten-for-the-kernel");
  Check(answer.ok() == (c.failing == Step::kNone), "answer-to-the-kernel");
  bool replied = answer.ok() || c.failing == Step::kReply;
  Check(g_request.replies == (replied ? 1 : 0), "answer-to-the-kernel");
  Check(!replied || g_request.errnum == EOPNOTSUPP, "answer-to-the-kernel");
  if (!answer.ok()) CheckError(c, answer);
}

void CheckAnswer(const Case &c, const absl::Status &answer) {
  Check(!g_request.in_flight && g_request.transactions == 0, "left-open");
  Check(g_request.dropped || !g_request.changed, "not-dropped");
  if (c.object == Object::kStub) {
    Check(g_request.refused && g_request.replies == 1 && !g_request.asked,
          "stub");
    return;
  }
  Check(!g_request.refused, "refused");
  if (IsTheKernelsOwn(c)) {
    CheckTheKernelsOwn(c, answer);
    return;
  }
  Check((g_request.replies == 1) == g_request.succeeded, "answer");
  Check(g_request.replies == 0 || g_request.errnum == 0, "answer");
  Check(answer.ok() == (g_request.succeeded && c.failing != Step::kReply),
        "answer");
  if (!answer.ok()) CheckError(c, answer);
}

// What the cache says after a change that nothing hindered: the next read asks
// no disk.
void CheckAllIsRecorded(const Case &c) {
  const KnownOf &db = g_request.db;
  if (c.object == Object::kDeadHeld) {
    Check(db.xattr == Known::kNo && db.other != Known::kAfter &&
              db.attributes == Known::kNo,
          "recorded-though-a-dead-mount-writes");
    return;
  }
  Check((db.attributes == Known::kAfter) == MayBeKnown(c.object),
        "attributes-not-recorded");
  bool may = kName != Name::kDerived &&
             (kName != Name::kCapability || c.may_record_capability);
  Check((db.xattr == Known::kAfter) == may, "xattr-not-recorded");
  if (!g_request.other.empty()) {
    Check(db.other == Known::kAfter, "other-not-recorded");
  }
}

// A case, which begins from an object and a DirCacheFS of its own.
void ProveRequest(const Case &c) {
  if (!IsOfPart<PART, PARTS>()) return;
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  ShortBytes value = AnyLongValue(kLonger);
  AnObject(c, value);
  XattrContext ctx;
  Kernel kernel;
  ctx.get().kernel_cache = &kernel;
  if (kName == Name::kAclOfTwoNames) {
    ctx.get().filesystem.two_named_xattrs = kTwoNames;
  }
  if (kName == Name::kDerived) {
    ctx.get().filesystem.derived_xattrs = "system.nfs4_";
  }
  if (c.object == Object::kDeadHeld) {
    ctx.get().dead_held.insert(kRequestInode);
  }
#ifdef ON_NFS
  g_suspect = {.id = kRequestInode, .is = c.object == Object::kSuspect};
  HiddenFilesOfNothing hidden_files;
  hidden_files.GiveTo(ctx.get());
#endif
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  Storage<DirCacheFS> fs;
  new (&fs.value) DirCacheFS(ctx.get(), options.value, absl::UnixEpoch());
  if (c.object == Object::kOpen) NoteOpen(fs.value, kRequestInode);
  if (c.object == Object::kWritten) NoteWritten(fs.value, kRequestInode);
  Storage<FuseRequest> request;
  InodeId id = c.object == Object::kStub ? kStub : kRequestInode;

  absl::Status answer =
      kRemove ? fs.value.Removexattr(state, request.value, id, g_request.name)
              : fs.value.Setxattr(state, request.value, id, g_request.name,
                                  g_request.value, g_request.flags);

  CheckWhatIsKnownIsTrue();
  CheckTheInvariant();
  CheckWhatIsNoted(IsNotedAsReleased(fs.value, kRequestInode));
  CheckAnswer(c, answer);
  bool needs_ids =
      kRemove ? kName == Name::kCapability : g_request.name == kAccessAcl;
  Check(!g_request.ids_read || needs_ids, "ids-read-for-nothing");
  bool cached = c.object != Object::kStub && c.object != Object::kRemoved;
  if (cached && c.owns && c.failing == Step::kNone && !IsTheKernelsOwn(c)) {
    CheckAllIsRecorded(c);
  }
#ifdef VACUITY_ACCEPT
  if (answer.ok() && cached && !IsTheKernelsOwn(c)) {
    Check(false, "vacuity-accept");
  }
#endif
}

// Of the capability: a removal that is the kernel's own, each step that it has
// failing too.
void ProveTheKernelsOwn() {
  for (Object object : {Object::kClosed, Object::kOpen, kOfAnother,
                        Object::kRemoved, Object::kStub}) {
    ProveRequest({.object = object, .lacks_cap_setfcap = true});
    ProveRequest({.object = object, .in_a_chown = true});
  }
  ProveRequest({.lacks_cap_setfcap = true, .in_a_chown = true});
  for (Step step : {Step::kNoRow, Step::kGetAttr, Step::kReply}) {
    ProveRequest({.failing = step, .lacks_cap_setfcap = true});
  }
  for (Step step : {Step::kStatRemoved, Step::kReply}) {
    ProveRequest({.object = Object::kRemoved,
                  .failing = step,
                  .lacks_cap_setfcap = true});
  }
}

void Prove() {
  if (kRemove && kName == Name::kCapability) ProveTheKernelsOwn();
  for (Object object :
       {Object::kClosed, Object::kOpen, Object::kWritten, kOfAnother,
        Object::kUnlinked, Object::kRemoved, Object::kStub}) {
    ProveRequest({.object = object});
  }
  for (uint64_t step = 1; step <= static_cast<uint64_t>(kLastStep); ++step) {
    for (Object object : {Object::kClosed, Object::kOpen, Object::kRemoved}) {
      ProveRequest({.object = object, .failing = static_cast<Step>(step)});
    }
  }
  for (Object object : {Object::kClosed, Object::kOpen}) {
    ProveRequest({.object = object, .other_attributes = true});
  }
  ProveRequest({.unknown_xattrs = true});
  ProveRequest({.owns = false});
  ProveRequest({.may_record_capability = false});
  ProveRequest({.gone = !kRemove});
  for (Object object : {Object::kClosed, Object::kRemoved}) {
    ProveRequest({.object = object, .cap_fsetid = true});
    ProveRequest({.object = object, .namespaced_cap_fsetid = true});
  }
  for (Step step :
       {Step::kRecord, Step::kRecordAttributes, Step::kRecordOther}) {
    ProveRequest({.failing = step, .ends = true});
  }
  for (Step step : {Step::kSyscall, Step::kSyscallThatChanged}) {
    ProveRequest({.failing = step, .refresh_fails = true});
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
