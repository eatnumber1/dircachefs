// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole SETATTR (dcfs/dir_cache_fs_attributes.cc: Setattr, as it is, with
// SetattrRemoved, AttrChangePhase3, ReplyAfterSet, EntryAfterPhase2 and what
// they call there, and RecordPhase3Xattr and RecordPhase3Attrs), for crux-llvm,
// over the stubs of the database, the backing filesystem, the caller and the
// reply (xattr_request_stubs.cc, setattr_stubs.cc).
//
// Proved, for a chmod, a chown, a chown that changes neither id, a truncate, an
// access time, a modification time, and the removal of privilege that the
// kernel asks for before a write; of a file or a directory that is open in dcfs
// or not, open for writing, one that was written and closed, one that a dead
// mount may write, one whose last name went behind dcfs, a removed object and a
// stub; for a local filesystem and a server that checks the caller; and
// for a failure of any one step:
// - at each commit, when the syscall is made, and at the end, the database says
//   of the attributes, of the access ACL and of the capability what the backing
//   filesystem has, or nothing, also where a syscall that failed changed them;
//   what the change leaves as it was is not forgotten;
// - the backing filesystem is asked once, as the caller, for what the request
//   says, and not at all once a step before it failed. The caller's privilege
//   goes with a truncate that says so, unless the server decides, and before a
//   write, but for a writer that is shown to keep it; a chown has CAP_FSETID
//   exactly if the caller holds it over the object, and root's lacks CAP_FOWNER
//   where it is shown to;
// - a truncate(2) is told apart from an ftruncate(2), which goes through the
//   write descriptor that dcfs holds, if any, and, but on a server, from what
//   may be an open(2) with O_TRUNC and from nfsd's, which sets the times;
// - the caller is told of a change exactly if the syscall said that there was
//   one, with the attributes read after it, and else the error of the step that
//   failed. What phase 3 cannot read or record is no error; nothing looks for
//   the request's interrupt;
// - an answer from the row, as nothing could be read after the change, is a
//   line at ERROR, with the error, unless that is ENOENT; the line comes only
//   where the daemon's limit lets it (harness_log_limits.cc);
// - the kernel may keep the attributes only if they were read after the change,
//   and no change of them can go unseen; where it is not told them after a
//   change, those that it has are dropped;
// - whether the owner is mapped is forgotten before the syscall, also what
//   another request learnt of it right before phase 1;
// - the access time that dcfs keeps for a directory goes exactly if the request
//   sets another and the backing filesystem took it, or may have;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the object, of the database and of what a power cut leaves
//   of it, when the syscall returns, and at each commit; and what is noted of a
//   written file for its last FORGET has no store before it that its row does
//   not owe;
// - on NFS (ON_NFS), all this of an object whose attributes the server may
//   still change (HiddenFiles::IsSuspect) too: the attributes are not recorded,
//   and the xattrs are. And the time that dcfs keeps for a directory, to give
//   it back, goes exactly if the request set another, before that is read;
// - where nothing fails and no other change overlaps, all that may be recorded
//   is; where another overlaps, nothing.
//
// Whether a record may be made is decided in dcfs/backing.cc, which runs here
// as it is: the planted mistakes of that are harness_xattr_record.cc's and
// xattr_remove_acl's.
//
// Assumed: beside the invariant, that a row which the disk still has of a
// removed object is dirty there ("removed-ones-old-row" in
// xattr_request_stubs.cc). That is change-not-owed, of an object whose removal
// is not synced yet: with its removal synced the disk has no such row.
//
// Not covered: how the backing filesystem is asked (SetAttr and SetAttrFd in
// dcfs/backing.cc); that a request that sets no size says no write descriptor,
// which nothing reads then; a request that sets several things, but for nfsd's
// truncate, a time alone to now, or none of what dcfs knows; two failures, but
// for those of the read for the reply; a step that fails for a server, or where
// a dead mount may write; an object with an ACL of two names, or a row with no
// times; that the record of the capability may be one that a store unseen took
// away; a subvolume; on NFS, a cache that missed removals
// (HiddenNameNotes::Before); a read of the owner before the change that
// succeeds but is not recorded (AnswerUnrecorded), or after which the row is
// gone (ESTALE); a directory that dcfs is mounted over; how a stub is refused;
// what the database does with a phase 1 (metadata_cache.cc); a commit that
// fails but is durable; other times than the ones here; the access time in a
// reply for which nothing could be read; that of a removed object where the set
// of it failed and the look after it too; that the reply arrives (one that
// fails counts as told, and the kernel's attributes are not dropped then); what
// else is logged.

#include <asm-generic/errno.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/capability_set.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/held.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/removed_files.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/noted_opens.h"
#include "tools/parser_proof/open_file_slot.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/read_attrs_ghost.h"
#include "tools/parser_proof/setattr_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

#ifdef ON_NFS
#include "tools/parser_proof/suspect_ghost.h"
#endif

namespace dcfs {
namespace {

// What the stubs of the table take for a slot of it (open_file_slot.h).
static_assert(sizeof(RemovedSlot) == sizeof(RemovedFiles::Table::value_type));

// The run takes one of these (WHAT): the cases of all in one take crux far
// longer than apart.
enum class What { kMode, kOwner, kNothing, kSize, kAtime, kMtime };
constexpr What kWhat = What::WHAT;
// ... and of what comes after the change, or of all else.
#ifdef THE_REPLY
constexpr bool kTheReply = true;
#else
constexpr bool kTheReply = false;
#endif
// Whether one of its requests asks the caller's rights over the owner.
constexpr bool kReadsTheOwner =
    kWhat == What::kOwner || kWhat == What::kSize || kWhat == What::kNothing;
enum class Object {
  kClosed,
  kOpen,
  kWriter,
  kWritten,
  kDeadHeld,
  // The server may still change its attributes (HiddenFiles::IsSuspect), which
  // is on NFS alone. A change of its xattrs is seen.
  kSuspect,
  // Its last name went behind dcfs, which has not seen that.
  kUnlinked,
  kRemoved,
  kRemovedWriter,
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
  bool directory = false;
  bool server = false;
  bool root = false;
  bool ends = false;
  bool owns = true;
  bool cap_fsetid = false;
  bool namespaced_cap_fsetid = false;
  bool without_cap_fowner = false;
  bool in_a_chown = false;
  bool kill_suidgid = false;
  // The kernel's removal of the capability came right before.
  bool capability_removed = false;
  bool capability_absent = false;
  // The request says the handle of an open, as an ftruncate(2)'s does.
  bool says_a_handle = true;
  // The request sets the modification time to now too, as nfsd's of a size
  // does.
  bool of_nfsd = false;
  // dcfs holds a write descriptor of the open file.
  bool write_fd = false;
  bool may_record_capability = true;
  bool no_times = false;
  bool owner_may_change = false;
  RowThen row_then = RowThen::kThere;
  Refresh refresh = Refresh::kWorks;
  bool stat_then_fails = false;
  bool changed_first = false;
  // The row's attributes are unknown, though nobody has it open; or known, of a
  // file that is open for reading with no record of that
  // (FileHolds::HoldForReading).
  bool other_attributes = false;
  // The database says nothing of the xattrs.
  bool unknown_xattrs = false;
};

constexpr InodeId kStub = -5;

bool IsRemoved(const Case &c) {
  return c.object == Object::kRemoved || c.object == Object::kRemovedWriter;
}
bool IsWriter(const Case &c) {
  return c.object == Object::kWriter || c.object == Object::kRemovedWriter;
}
// Whether dcfs has it as one that the kernel may store to until it forgets it.
bool IsWritten(const Case &c) {
  return c.object == Object::kWriter || c.object == Object::kWritten;
}
bool IsOpen(const Case &c) { return c.object == Object::kOpen || IsWriter(c); }

// Whether it is the kernel's removal of privilege before a write.
bool IsForAWrite(const Case &c) {
  return kWhat == What::kNothing && IsWriter(c) && !c.in_a_chown;
}

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    Check(static_cast<InodeId>(ino) == kRequestInode, "drop-of-another");
    Check(g_request.asked && g_request.transactions == 0, "drop-early");
    Check(!g_request.in_flight || !g_request.succeeded, "drop-early");
    Check(g_request.replies == 0, "drop-after-the-reply");
    g_request.dropped = true;
    if (g_request.failing == Step::kDrop) return AnyErrno();
    return absl::OkStatus();
  }
};

SetattrRequest ARequest(const Case &c) {
  SetattrRequest request;
  if (c.says_a_handle) request.fh = 1;
  AttrChanges &set = request.changes;
  set.mode = kWhat == What::kMode;
  // (The kernel sends either id alone too.)
  set.uid = kWhat == What::kOwner;
  set.gid = kWhat == What::kOwner && !c.root;
  set.size = kWhat == What::kSize;
  set.atime = kWhat == What::kAtime;
  set.mtime = kWhat == What::kMtime || c.of_nfsd;
  set.mtime_now = c.of_nfsd;
  set.kill_suidgid = c.kill_suidgid;
  request.mode = Any32("new-mode");
  request.uid = Any32("new-owner");
  request.gid = Any32("new-group");
  request.size = Any64("new-size");
  request.atime = Any64("new-atime");
  request.atimensec = Any32("new-atime-nsec");
  request.mtime = Any64("new-mtime");
  request.mtimensec = Any32("new-mtime-nsec");
  return request;
}

Attributes AnyAttributes(bool directory) {
  constexpr uint32_t kBits = 07777;
  // More than one, and not kLinksUnknown.
  constexpr uint32_t kLinks = 2;
  return {.mode = (directory ? S_IFDIR : S_IFREG) | (Any32("mode") & kBits),
          .owner = Any32("owner"),
          .group = Any32("group"),
          .links = kLinks,
          // (At most the largest off_t.)
          .size = Any64("size") >> 1};
}

// How the size of `request` must be set. One with no handle is a truncate(2)'s,
// or an open(2)'s with O_TRUNC, which sets the times where a truncate(2) may
// not: never by the path if it can be that, but on a server, which must know
// the caller. nfsd's sets the times too. The write descriptor is for an
// ftruncate(2) alone: a truncate(2) of a file that takes no open for writing is
// refused.
void HowItMustTruncate(const Case &c, const SetattrRequest &request) {
  if (kWhat != What::kSize) return;
  bool may_be_an_open = IsOpen(c) && request.size == 0;
  g_setattr.truncates_by_path =
      !c.says_a_handle && (c.server || (!may_be_an_open && !c.of_nfsd));
  g_setattr.through_the_writers = c.says_a_handle && c.write_fd;
}

void WhatMustBeTold(const Case &c) {
  bool for_a_write = IsForAWrite(c);
  g_setattr.remove_capability = for_a_write;
  // Its writer keeps the bits if it is shown to hold CAP_FSETID: only one that
  // does lets the kernel take the capability first.
  bool keeps = c.capability_removed && c.cap_fsetid;
  bool truncate_kills = kWhat == What::kSize && c.kill_suidgid && !c.server;
  g_setattr.kill_priv = (for_a_write && !keeps) || truncate_kills;
  g_setattr.runs_a_chown =
      kWhat == What::kOwner || (kWhat == What::kNothing && !for_a_write);
  g_setattr.server_checks = c.server;
  g_setattr.may_ask_for_a_chown = kWhat == What::kNothing && IsWriter(c);
  // What the syscalls change beside the attributes. (A server may give the ACL
  // that it shows any value where the owner or the bits change.)
  bool server_changes_acl =
      c.server && (g_setattr.runs_a_chown || g_setattr.kill_priv);
  g_request.other_stays = kWhat != What::kMode && !server_changes_acl;
  bool takes_the_capability =
      g_setattr.runs_a_chown || kWhat == What::kSize || for_a_write;
  g_request.xattr_stays = c.capability_absent || !takes_the_capability;
}

ObjectState TheObjectOf(const Case &c) {
  return {.is_dir = c.directory,
          .links = IsRemoved(c) ? 0 : g_setattr.before.links,
          .open = IsOpen(c),
          .written = IsWritten(c),
          .unseen = IsOpen(c) || g_setattr.unseen,
          .row = !IsRemoved(c)};
}

void AnObject(const Case &c) {
  g_request = {};
  g_setattr = {};
  g_request.name = kCapabilityXattr;
  g_request.other = kAccessAcl;
  g_request.failing = c.failing;
  g_request.error = AnyError();
  g_request.ends = c.ends;
  g_request.open = IsOpen(c);
  g_request.removed = IsRemoved(c);
  g_request.owns = c.owns;
  g_request.may_record_capability = c.may_record_capability;
  g_request.cap_fsetid = c.cap_fsetid;
  g_request.namespaced_cap_fsetid = c.namespaced_cap_fsetid;
  g_request.in_a_chown = c.in_a_chown;
  if (c.root) g_request.caller = 0;
  g_setattr.before = AnyAttributes(c.directory);
  g_setattr.last_recorded = AnyAttributes(c.directory);
  g_setattr.after = AnyAttributes(c.directory);
  g_request.owner = g_setattr.before.owner;
  g_request.group = g_setattr.before.group;
  g_request.mode = static_cast<uint16_t>(g_setattr.before.mode);
  // Of a removed object the database has nothing, nor of the attributes of one
  // that may change unseen.
  g_setattr.unseen = IsWriter(c) || IsWritten(c) || c.object == kOfAnother;
  if (c.object == Object::kUnlinked) {
    g_setattr.before.links = g_setattr.after.links = 0;
  }
  bool known = !IsOpen(c) && !g_setattr.unseen && c.object != Object::kUnlinked;
  if (known == c.other_attributes) g_request.db.attributes = Known::kNo;
  if (c.unknown_xattrs) g_request.db.xattr = g_request.db.other = Known::kNo;
  if (IsRemoved(c)) {
    g_request.db = {
        .xattr = Known::kNo, .other = Known::kNo, .attributes = Known::kNo};
  }
  g_request.after = {.name = {}, .value = AnyLongValue(0), .gone = 1};
  g_request.other_after = {
      .name = {}, .value = AnyLongValue(kLonger), .gone = 0};
  g_setattr.no_times = c.no_times;
  g_setattr.capability_absent = c.capability_absent;
  g_setattr.shown_without_cap_fowner = c.without_cap_fowner;
  g_setattr.over_the_inode = CapabilitySet::FromKernel(Any64("capabilities"));
  g_setattr.owner_may_change = c.owner_may_change;
  g_setattr.row_then = c.row_then;
  g_setattr.refresh = c.refresh;
  g_setattr.stat_then_fails = c.stat_then_fails;
  g_setattr.changed_first = c.changed_first;
  WhatMustBeTold(c);
  if (kTellsOfRows && c.object != Object::kStub) {
    AnyRowsOf(TheObjectOf(c));
  }
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  // (That there are such rows is all that these ask of them.)
  g_request.has_rows = false;
#endif
}

// The object's record as a removed one, which has its attributes as they were.
void ARemovedOne() {
  g_removed_record.id = kRequestInode;
  std::construct_at(Cleared(g_removed_record.row));
  CachedAttr &row = g_removed_record.row;
  row.btime = absl::UnixEpoch();
  row.times = {.atime = absl::FromUnixSeconds(kStamp),
               .mtime = absl::FromUnixSeconds(kModifiedAt),
               .ctime = absl::FromUnixSeconds(kChangedBefore)};
  row.st.st_mode = g_setattr.before.mode;
  row.st.st_nlink = 0;
  static RawOpenFile descriptor;
  descriptor.fd = kRequestRemovedFd;
  g_removed_record.fd = &descriptor;
}

enum class Line : uint8_t { kUnrecorded };
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kError,
     .begins = ": the backing change happened",
     .after = "reply"},
});

// Whether the change was made and there is nothing to tell of it.
bool CannotAnswer(const Case &c) {
  if (IsRemoved(c)) return c.stat_then_fails;
  return c.row_then != RowThen::kThere;
}

void CheckError(const Case &c, const absl::Status &answer) {
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  int error = CarriedErrno(answer);
  if (g_request.succeeded && c.failing != Step::kReply) {
    if (IsRemoved(c)) {
      Check(error == g_request.error, "error");
    } else if (c.row_then == RowThen::kGone) {
      Check(error == ESTALE, "error");
    } else {
      Check(absl::IsInternal(answer), "error");
    }
    return;
  }
  Check(g_request.failed, "error-of-no-step");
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

// The access time that dcfs keeps of a directory, in its row or in the record
// of a removed one.
void CheckTheStamp(const Case &c) {
  bool sets = kWhat == What::kAtime;
  bool dropped = IsRemoved(c) ? !g_removed_record.row.times.has_value()
                              : g_setattr.stamp_dropped;
  if (!sets || !g_request.changed) {
    // (A failure to look may have taken it.)
    bool looked = !g_request.asked || !c.stat_then_fails;
    Check(!dropped || (sets && !looked), "stamp-lost");
  } else {
    Check(dropped, "stamp-kept");
  }
}

// The line that a reply comes from what dcfs had, as nothing could be read: not
// of an ENOENT, which stands for an object that went meanwhile.
void CheckUnreadLine(const Case &c) {
  bool unread = g_request.succeeded && !CannotAnswer(c) &&
                g_setattr.unread != 0 &&
                !absl::IsNotFound(
                    *reinterpret_cast<const absl::Status *>(&g_setattr.unread));
  const WrittenLine &line = LineOf(Line::kUnrecorded);
  Check(line.times == (unread ? 1 : 0), "unread-not-said");
  Check(!unread || line.status == g_setattr.unread, "line-of-another-failure");
}

void CheckAnswer(const Case &c, const absl::Status &answer) {
  Check(!g_request.in_flight && g_request.transactions == 0, "left-open");
  if (c.object == Object::kStub) {
    Check(g_request.refused && g_request.replies == 1 && !g_request.asked,
          "stub");
    return;
  }
  Check(!g_request.refused, "refused");
  Check(g_request.asked || g_request.failed, "not-asked");
  Check(!g_request.changed || g_request.replies == 1 || g_request.dropped,
        "not-dropped");
  bool told = g_request.succeeded && !CannotAnswer(c);
  Check((g_request.replies == 1) == told, "answer");
  Check(answer.ok() == (told && c.failing != Step::kReply), "answer");
  if (!answer.ok()) CheckError(c, answer);
  CheckUnreadLine(c);
  CheckTheStamp(c);
  // What stays true is not read from the disk again for nothing.
  if (!IsRemoved(c) && !c.unknown_xattrs) {
    Check(!g_request.xattr_stays || g_request.db.xattr == Known::kBefore,
          "forgotten-for-nothing");
    Check(!g_request.other_stays || g_request.db.other == Known::kBefore,
          "forgotten-for-nothing");
  }
}

// What the cache says after a change that nothing hindered.
void CheckAllIsRecorded(const Case &c) {
  const KnownOf &db = g_request.db;
  bool unseen = c.object == Object::kDeadHeld;
  bool attributes = !IsOpen(c) && !IsWritten(c) && c.object != kOfAnother &&
                    !c.no_times && c.object != Object::kUnlinked;
  Check((db.attributes == Known::kAfter) == attributes,
        "attributes-not-recorded");
  Check(g_request.other_stays || (db.other == Known::kAfter) == !unseen,
        "other-not-recorded");
  Check(g_request.xattr_stays ||
            (db.xattr == Known::kAfter) == (!unseen && c.may_record_capability),
        "xattr-not-recorded");
}

void ProveRequest(const Case &c) {
  if (!IsOfPart<PART, PARTS>()) return;
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_log = {.named = kLines};
  AnObject(c);
  ARemovedOne();
  Storage<SetattrRequest> request;
  std::construct_at(Cleared(request.value), ARequest(c));
  g_setattr.request = &request.value;
  HowItMustTruncate(c, request.value);
  // The open file, which nothing destroys: its descriptor is a number.
  Storage<HeldBox<BackingFile>> open_file;
  BackingFile &file =
      std::construct_at(Cleared(open_file.value), BackingFile())->value;
  *reinterpret_cast<int *>(&file.fd) = kRequestOpenFd;
  file.refs = 1;
  file.writable_refs = IsWriter(c) ? 1 : 0;
  file.capability_removed = c.capability_removed;
  if (c.write_fd) {
    std::optional<FileDescriptor> &write_fd = file.write_fd;
    *reinterpret_cast<int *>(&write_fd.emplace()) = kRequestWriteFd;
  }
  OpenFileSlot slot = {
      .id = kRequestInode,
      .file = reinterpret_cast<RawOpenFile *>(&open_file.value)};
  g_open_record = &slot;

  XattrContext ctx;
  Kernel kernel;
  ctx.get().kernel_cache = &kernel;
  ctx.get().filesystem.checks_the_requester = c.server;
  ctx.get().filesystem.nfs4_acls = c.server;
  if (c.object == Object::kDeadHeld) ctx.get().dead_held.insert(kRequestInode);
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
  if (IsOpen(c)) {
    NoteOpen(fs.value, kRequestInode);
  }
  if (IsWriter(c)) {
    NoteOpenForWriting(fs.value, kRequestInode);
  }
  if (IsWritten(c)) NoteWritten(fs.value, kRequestInode);
  Storage<FuseRequest> fuse;
  InodeId id = c.object == Object::kStub ? kStub : kRequestInode;

  absl::Status answer = fs.value.Setattr(state, fuse.value, id, request.value);

  CheckWhatIsKnownIsTrue();
  CheckTheInvariant();
  CheckWhatIsNoted(IsNotedAsReleased(fs.value, kRequestInode));
  CheckAnswer(c, answer);
  Check(g_attrs_read_parts == 0, "attributes-read-left-open");
  Check(!file.capability_removed || !IsOpen(c) || c.failing == Step::kCaller,
        "capability-removed-kept");
  bool cached = c.object != Object::kStub && !IsRemoved(c);
  Check(!cached || !g_request.asked ||
            !ctx.get().owner_is_mapped.contains(kRequestInode),
        "owner-not-forgotten");
  if (cached && c.owns && c.failing == Step::kNone) CheckAllIsRecorded(c);
#ifdef ON_NFS
  bool sets_mtime = kWhat == What::kMtime || c.of_nfsd;
  Check(g_setattr.kept_time_dropped ==
            (sets_mtime && cached && g_request.succeeded),
        "kept-time");
#endif
#ifdef VACUITY_ACCEPT
  if (answer.ok() && cached) Check(false, "vacuity-accept");
#endif
}

constexpr Object kObjects[] = {Object::kClosed,  Object::kOpen,
                               Object::kWriter,  Object::kWritten,
                               kOfAnother,       Object::kUnlinked,
                               Object::kRemoved, Object::kRemovedWriter,
                               Object::kStub};

// Who asks, and for what.
void ProveTheCallers(Object object) {
  ProveRequest({.object = object, .cap_fsetid = true});
  ProveRequest({.object = object, .namespaced_cap_fsetid = true});
  ProveRequest({.object = object, .root = true});
  ProveRequest({.object = object, .root = true, .without_cap_fowner = true});
  ProveRequest({.object = object, .without_cap_fowner = true});
  if (kWhat == What::kSize) {
    ProveRequest({.object = object, .kill_suidgid = true});
    ProveRequest({.object = object,
                  .namespaced_cap_fsetid = true,
                  .kill_suidgid = true});
    ProveRequest({.object = object, .server = true, .kill_suidgid = true});
  }
}

void ProveTheWrites(Object object) {
  ProveRequest({.object = object, .in_a_chown = true});
  ProveRequest({.object = object, .capability_removed = true});
  ProveRequest(
      {.object = object, .cap_fsetid = true, .capability_removed = true});
  ProveRequest(
      {.object = object, .in_a_chown = true, .capability_removed = true});
  ProveRequest({.object = object,
                .failing = Step::kCapFsetid,
                .capability_removed = true});
}

// How the size is set.
void ProveTheWaysToTruncate() {
  for (Object object : kObjects) {
    ProveRequest({.object = object, .says_a_handle = false});
    ProveRequest({.object = object, .server = true, .says_a_handle = false});
    ProveRequest({.object = object, .says_a_handle = false, .of_nfsd = true});
    ProveRequest({.object = object,
                  .server = true,
                  .says_a_handle = false,
                  .of_nfsd = true});
  }
  ProveRequest({.failing = Step::kSyscall, .says_a_handle = false});
  for (Object object : {Object::kWriter, Object::kRemovedWriter}) {
    for (bool says_a_handle : {false, true}) {
      ProveRequest(
          {.object = object, .says_a_handle = says_a_handle, .write_fd = true});
      ProveRequest({.object = object,
                    .server = true,
                    .says_a_handle = says_a_handle,
                    .write_fd = true});
    }
  }
}

// What else can fail, or be, after the change.
void ProveTheReply(Object object) {
  for (bool directory : {false, true}) {
    for (Refresh refresh :
         {Refresh::kWorks, Refresh::kUnrecorded, Refresh::kUnread}) {
      ProveRequest({.object = object,
                    .failing = Step::kStatx,
                    .directory = directory,
                    .refresh = refresh});
    }
    for (Step step : {Step::kSyscall, Step::kSyscallThatChanged}) {
      ProveRequest({.object = object, .failing = step, .directory = directory});
      // (Clang reads the bytes of the answer that is not there before it looks
      // whether there is one, which crux-llvm refuses.)
      if (object == Object::kRemoved && kWhat == What::kAtime) continue;
      ProveRequest({.object = object,
                    .failing = step,
                    .directory = directory,
                    .refresh = Refresh::kUnread,
                    .stat_then_fails = true});
    }
    ProveRequest({.object = object, .directory = directory, .no_times = true});
  }
  for (RowThen then : {RowThen::kGone, RowThen::kUnread}) {
    ProveRequest({.object = object, .row_then = then});
  }
  ProveRequest({.object = object, .owner_may_change = true});
  ProveRequest({.object = object, .stat_then_fails = true});
}

// A set of the access time beside something else, which was changed.
void ProveTheEarlierSteps() {
  for (Object object : {Object::kClosed, Object::kRemoved}) {
    for (Step step : {Step::kSyscall, Step::kSyscallThatChanged}) {
      ProveRequest({.object = object,
                    .failing = step,
                    .directory = true,
                    .changed_first = true});
    }
  }
}

void ProveTheFailures() {
  for (uint64_t step = 1; step <= static_cast<uint64_t>(kLastStep); ++step) {
    // (Below, where the attributes are not known: no other one takes it.)
    if (static_cast<Step>(step) == Step::kReadOwner) continue;
    for (Object object : {Object::kClosed, Object::kWriter, Object::kRemoved}) {
      ProveRequest({.object = object, .failing = static_cast<Step>(step)});
    }
  }
}

void ProveUnknownAttributes() {
  for (Object object : {Object::kClosed, Object::kOpen}) {
    ProveRequest({.object = object, .other_attributes = true});
    if (kReadsTheOwner) {
      ProveRequest({.object = object,
                    .failing = Step::kReadOwner,
                    .other_attributes = true});
    }
  }
}

void Prove() {
  if (kTheReply) {
    for (Object object :
         {Object::kClosed, Object::kOpen, kOfAnother, Object::kRemoved}) {
      ProveTheReply(object);
    }
    if (kWhat == What::kAtime) ProveTheEarlierSteps();
    return;
  }
  if (kWhat == What::kSize) {
    ProveTheWaysToTruncate();
    ProveRequest({.failing = Step::kSyscall, .kill_suidgid = true});
  }
  for (Object object : kObjects) {
    ProveRequest({.object = object});
    ProveRequest({.object = object, .directory = true});
    ProveRequest({.object = object, .server = true});
  }
  ProveTheFailures();
  ProveUnknownAttributes();
  ProveRequest({.unknown_xattrs = true});
  ProveRequest({.owns = false});
  ProveRequest({.capability_absent = true});
  ProveRequest({.may_record_capability = false});
  for (Step step :
       {Step::kRecord, Step::kRecordAttributes, Step::kRecordOther}) {
    ProveRequest({.failing = step, .ends = true});
  }
  for (Object object : {Object::kClosed, Object::kRemoved}) {
    ProveTheCallers(object);
  }
  if (kWhat == What::kNothing) {
    ProveTheWrites(Object::kWriter);
    ProveTheWrites(Object::kRemovedWriter);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
