// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole LOOKUP (dcfs/dir_cache_fs.cc, as it is, with RecordObjectOfHandle,
// RefusesTheWalk, EntryAtName, EntryOfKnownDirectory, LastKnownEntry,
// RequireAttr, EntryTimeoutFor, NameTimeoutIn, NegativeTimeoutIn and ReplyEntry
// there), for crux-llvm, over the stubs of the database, of what resolves a
// name, of the server's decision, of the object's entry and of the reply
// (lookup_stubs.cc).
//
// Proved, for a name, "." and ".." in the root, a directory, one that a handle
// leads to and the stubs of a subvolume and of another boundary; for a name
// that leads to an object, a boundary or nothing; and for a failure of any one
// step, with any errno:
// - once a step failed that the answer needs, the caller is told its errno,
//   ESTALE of a stub whose row is gone;
// - "." answers with the directory, once its object has a row, and ".." with
//   its parent, that of a subvolume whose row is gone too; any other name in a
//   stub is refused;
// - a name is answered with what it leads to, or as absent, and one in the root
//   is noted before its entry is read;
// - a caller who may not walk through a directory that the kernel cannot judge
//   is told the server's errno; but ENOMEM if the kernel may hold what the name
//   leads to, or if that cannot be told, unless the errno is EINTR or ESTALE;
// - a directory whose attributes cannot be read is answered with those of its
//   row, or as empty if a mountpoint covers it, which the kernel is not to
//   keep, but not after EINTR or ENOMEM, or an ESTALE of one that is gone, or
//   without times in the row;
// - the kernel may keep a name for ever, and not at all if it cannot judge who
//   searches the directory, if nothing of the directory is recorded, if the NFS
//   client may have made the name, or if what it leads to may move below a
//   mountpoint;
// - what was told is counted as looked up once, and nothing is if the reply
//   fails or tells of nothing;
// - no placeholder is being made anew once the LOOKUP has ended, whatever
//   failed: a later request would change the one that the kernel holds.
//
// Not covered: how a name is resolved (LookupOrPopulate), a parent found
// (ParentOf) and the attributes read (EntryFor: harness_getattr.cc); what
// a placeholder made anew shows (PlaceholderAttr); a boundary's stub in the
// root that a mountpoint covers; a directory below a mountpoint; how it is
// decided whether the kernel searches the directory rightly, whether nothing of
// it is recorded and whose name it may be (KernelSearchesRightly,
// IsNeverRecorded, MayHaveNameOfClient); "." of a removed directory; names that
// a killed run may take away; the disks' spin-ups; two failures, but for those
// of a walk that is refused and of a row; what is logged.

#include <asm-generic/errno.h>
#include <linux/btrfs_tree.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/disk_wait.h"
#include "dcfs/handle_identity.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/lookup_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {
namespace {

// DirCacheFS's private member, as in harness_getattr.cc.
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct RemakingTag {};
constexpr auto MemberOf(RemakingTag);
template struct Expose<RemakingTag, &DirCacheFS::remaking_placeholder_>;

using Kind = LookupResult::Kind;

// chosen: an object that no other is, with a nodeid of a handle.
constexpr InodeId kOfHandle = static_cast<InodeId>(kDerivedNodeidBase) + 9;
// chosen: the tree of the first subvolume that btrfs makes.
constexpr InodeId kSubvolume = std::numeric_limits<InodeId>::min() + 256;
// chosen: any stub of another boundary.
constexpr InodeId kPlaceholder = kFirstPlaceholderStub + 9;

constexpr std::string_view kDot = ".";
constexpr std::string_view kDotDot = "..";
constexpr std::string_view kName = "name";

// The longest name that libc++ keeps inside the string (harness_getattr.cc).
constexpr size_t kMountpointName = 22;

struct Case {
  InodeId directory = kRequestInode;
  std::string_view name = kName;
  Kind leads_to = Kind::kFound;
  mode_t type = S_IFREG;
  LookupStep failing = LookupStep::kNone;
  // The directory has no row.
  bool absent_row = false;
  // There is a mountpoint.
  bool guarded = false;
  // A placeholder is made anew at each lookup, as of btrfs.
  bool made = false;
  uid_t caller = kRequestCaller;
  // Of an entry that cannot be read: a mountpoint covers its directory; and
  // what the row has.
  bool covered = false;
  mode_t row_type = S_IFDIR;
  bool row_times = true;
  LookupStep row_failing = LookupStep::kNone;
};

InodeId IdOf(Kind kind) {
  switch (kind) {
    case Kind::kFound:
      return kLookupChild;
    case Kind::kRefused:
      return kLookupChildStub;
    case Kind::kNegative:
    case Kind::kUnknown:
      return 0;
  }
}

uint64_t AModeOf(mode_t type) {
  return type | (Any32("permissions") & static_cast<uint32_t>(ALLPERMS));
}

struct stat ARow(mode_t type) {
  struct stat row = {};
  row.st_mode = static_cast<mode_t>(AModeOf(type));
  row.st_nlink = Any32("row-links");
  row.st_uid = Any32("row-owner");
  row.st_gid = Any32("row-group");
  row.st_size = static_cast<off_t>(Any64("row-size"));
  row.st_blocks = static_cast<blkcnt_t>(Any64("row-blocks"));
  row.st_blksize = Any32("row-block-size");
  // Any second of the first 136 years, and other nanoseconds for each, so that
  // no time is taken for another.
  row.st_atim = {.tv_sec = Any32("row-atime"), .tv_nsec = 0};
  row.st_mtim = {.tv_sec = Any32("row-mtime"), .tv_nsec = 1};
  row.st_ctim = {.tv_sec = Any32("row-ctime"), .tv_nsec = 2};
  return row;
}

void AWorld(const Case &c) {
  g_lookup = {};
  g_lookup.failing = c.failing;
  g_lookup.error = StatusToErrno(AnyErrno());
  g_lookup.directory = c.directory;
  g_lookup.name = c.name;
  g_lookup.absent_row = c.absent_row;
  g_lookup.found = {.kind = c.leads_to, .id = IdOf(c.leads_to)};
  g_lookup.held = Either("held");
  g_lookup.unresolved = c.failing == LookupStep::kAsk && Either("unresolved");
  g_lookup.searches = c.failing != LookupStep::kAsk && Either("searches");
  g_lookup.never_recorded = Either("never-recorded");
  g_lookup.of_client = Either("of-client");
  g_lookup.mode = AModeOf(c.type);
  g_lookup.number = Any64("number");
  g_lookup.row = ARow(c.row_type);
  g_lookup.generation = Any32("generation");
  g_lookup.row_times = c.row_times;
  g_lookup.row_failing = c.row_failing;
  g_lookup.may_be_gone = Either("may-be-gone");
}

absl::Status Answer(const Case &c) {
  AssertMayWaitForDisk();
  Request state;
  AskedRequest asked(c.directory, c.caller);
  Context &ctx = asked.ctx();
  ctx.filesystem.handle_format.emplace();
  if (c.guarded) {
    ctx.mountpoints.names.insert(std::string(kMountpointName, 'm'));
  }
  if (c.covered) ctx.mountpoints.ids.try_emplace(kLookupChild);
  if (c.made) {
    ctx.filesystem.empty_subvolume_dir_ino = BTRFS_EMPTY_SUBVOL_DIR_OBJECTID;
  }
  AWorld(c);
  DirCacheFS &fs = asked.fs();
  absl::Status answer = fs.Lookup(state, asked.request(), c.directory, c.name);
  Check(!(fs.*MemberOf(RemakingTag{})).has_value(), "still-being-made");
  return answer;
}

// The caller is told `right`, and nothing is replied but by a reply that fails.
void CheckTold(const Case &c, const absl::Status &answer, int right) {
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  Check(!answer.ok(), "answer");
  Check(g_lookup.replies == (c.failing == LookupStep::kReply ? 1 : 0),
        "replies");
  Check(StatusToErrno(answer) == right, "another-errno");
  Check(g_lookup.counted == 0, "counted");
}

void ProveFails(Case c, LookupStep step) {
  c.failing = step;
  absl::Status answer = Answer(c);
  int right = g_lookup.error;
  if (step == LookupStep::kNoRow) right = ESTALE;
  if (step == LookupStep::kRow) right = StatusToErrno(Cannot());
  CheckTold(c, answer, right);
}
void ProveFails(const Case &c, std::initializer_list<LookupStep> steps) {
  for (LookupStep step : steps) ProveFails(c, step);
}

// The kernel asks for the name of an object of `type`, or of none (0), each
// time.
bool IsAskedAgain(const Case &c, mode_t type) {
  bool may_move = c.guarded && type != 0 && type != S_IFDIR;
  return !g_lookup.searches || g_lookup.never_recorded || may_move ||
         (c.name == kName && g_lookup.of_client);
}

void CheckNameKept(const Case &c, mode_t type) {
  bool again = IsAskedAgain(c, type);
  Check(g_lookup.name_for_no_time == again, "name-kept");
  Check(g_lookup.name_for_ever == !again, "name-kept");
}

void CheckReplied(const absl::Status &answer) {
  Check(answer.ok() && g_lookup.replies == 1, "answer");
  Check(g_lookup.errnum == 0 && !g_lookup.refused, "refused");
}

// The reply has the entry of `right`.
void CheckEntry(const Case &c, const absl::Status &answer, InodeId right) {
  CheckReplied(answer);
  Check(!g_lookup.negative, "absent");
  Check(g_lookup.entry_of == right, "entry-of-another");
  Check(g_lookup.told == right, "tells-another");
  Check(g_lookup.told_generation == g_lookup.generation, "another-generation");
  Check(g_lookup.counted == 1, "counted");
  Check(g_lookup.told_attr.st_ino == g_lookup.number, "another-number");
  Check(g_lookup.noted == (c.directory == kRootInode && c.name == kName),
        "noted");
}

void ProveAnswers(const Case &c, InodeId right) {
  absl::Status answer = Answer(c);
  CheckEntry(c, answer, right);
  Check(g_lookup.told_attr.st_mode == g_lookup.mode, "another-mode");
  Check(g_lookup.attr_for_ever, "attributes-kept");
  CheckNameKept(c, c.type);
}

void ProveOfItself() {
  for (InodeId directory :
       {kRequestInode, kRootInode, kOfHandle, kPlaceholder}) {
    Case c = {.directory = directory, .name = kDot, .type = S_IFDIR};
    ProveAnswers(c, directory);
    ProveFails(c, {LookupStep::kEntry, LookupStep::kReply});
  }
  Case absent = {.directory = kOfHandle,
                 .name = kDot,
                 .type = S_IFDIR,
                 .absent_row = true};
  ProveAnswers(absent, kOfHandle);
  Check(!g_lookup.absent_row, "not-recorded");
  ProveFails(absent, LookupStep::kRecordObject);
  // Whether it has a row cannot be told: its entry says what is so.
  ProveAnswers({.directory = kOfHandle,
                .name = kDot,
                .type = S_IFDIR,
                .failing = LookupStep::kRow},
               kOfHandle);

  Case subvolume = {.directory = kSubvolume, .name = kDot, .type = S_IFDIR};
  ProveAnswers(subvolume, kSubvolume);
  Check(g_lookup.by_subvolume, "another-entry");
  ProveFails(subvolume, {LookupStep::kSubvolume, LookupStep::kReply});
}

void ProveOfItsParent() {
  Case c = {.name = kDotDot, .type = S_IFDIR};
  ProveAnswers(c, kLookupUp);
  ProveFails(c, {LookupStep::kParent, LookupStep::kEntry, LookupStep::kReply});
  for (InodeId stub : {kSubvolume, kPlaceholder}) {
    c.directory = stub;
    ProveAnswers(c, kLookupUp);
    ProveFails(c, {LookupStep::kRow, LookupStep::kEntry, LookupStep::kReply});
  }
  ProveFails(c, LookupStep::kNoRow);
  // The row of a subvolume may be gone: its parent is found by its tree.
  c.directory = kSubvolume;
  c.absent_row = true;
  ProveAnswers(c, kLookupUp);
  ProveFails(c, {LookupStep::kSubvolumeParent, LookupStep::kEntry});
}

// A name in a stub, which leads nowhere.
void ProveRefused() {
  for (InodeId stub : {kSubvolume, kPlaceholder}) {
    Case c = {.directory = stub};
    absl::Status answer = Answer(c);
    Check(answer.ok() && g_lookup.replies == 1, "answer");
    Check(g_lookup.refused && g_lookup.counted == 0, "a-stub-as-any-other");
    ProveFails(c, LookupStep::kReply);
  }
}

void ProveAbsent(Case c) {
  c.leads_to = Kind::kNegative;
  absl::Status answer = Answer(c);
  CheckReplied(answer);
  Check(g_lookup.negative, "absent");
  Check(g_lookup.counted == 0, "counted");
  CheckNameKept(c, 0);
  ProveFails(c, LookupStep::kReply);
}

// The server says no, or cannot be asked.
void ProveMayNotWalk(Case c) {
  c.failing = LookupStep::kAsk;
  absl::Status answer = Answer(c);
  Check(g_lookup.asked == 1 && g_lookup.entry_of == 0, "not-asked");
  bool passes = g_lookup.error == EINTR || g_lookup.error == ESTALE;
  bool may_be_held =
      g_lookup.unresolved || (c.leads_to != Kind::kNegative && g_lookup.held);
  if (passes || !may_be_held) {
    CheckTold(c, answer, g_lookup.error);
    return;
  }
  Check(answer.ok() && g_lookup.replies == 1, "answer");
  Check(g_lookup.errnum == ENOMEM, "unmounts-what-is-below");
  Check(g_lookup.counted == 0, "counted");
}

bool Same(const struct timespec &told, const struct timespec &right) {
  return told.tv_sec == right.tv_sec && told.tv_nsec == right.tv_nsec;
}

void CheckOwnerAndMode() {
  const struct stat &told = g_lookup.told_attr;
  const struct stat &row = g_lookup.row;
  Check(told.st_mode == row.st_mode && told.st_uid == row.st_uid &&
            told.st_gid == row.st_gid,
        "another-row");
}

// The reply has all that the row says.
void CheckRow() {
  CheckOwnerAndMode();
  const struct stat &told = g_lookup.told_attr;
  const struct stat &row = g_lookup.row;
  Check(told.st_nlink == row.st_nlink && told.st_size == row.st_size &&
            told.st_blocks == row.st_blocks &&
            told.st_blksize == row.st_blksize,
        "another-size");
  Check(Same(told.st_atim, row.st_atim) && Same(told.st_mtim, row.st_mtim) &&
            Same(told.st_ctim, row.st_ctim),
        "another-time");
}

// ... or, below a mountpoint, those of an empty directory of its owner's.
void CheckEmpty() {
  CheckOwnerAndMode();
  const struct stat &told = g_lookup.told_attr;
  Check(told.st_nlink == 2 && told.st_size == 0 && told.st_blocks == 0,
        "covered-not-empty");
  Check(Same(told.st_atim, {}) && Same(told.st_mtim, {}) &&
            Same(told.st_ctim, {}),
        "covered-with-times");
}

// The entry of what the name leads to cannot be read.
void ProveUnread(Case c) {
  c.failing = LookupStep::kEntry;
  absl::Status answer = Answer(c);
  int error = g_lookup.error;
  bool answers = error == ESTALE ? g_lookup.may_be_gone
                                 : error != EINTR && error != ENOMEM;
  if (!answers || c.leads_to == Kind::kRefused) {
    CheckTold(c, answer, error);
    return;
  }
  if (c.row_failing != LookupStep::kNone) {
    bool gone = c.row_failing == LookupStep::kNoRow;
    CheckTold(c, answer, gone ? ESTALE : StatusToErrno(Cannot()));
    return;
  }
  if (c.row_type != S_IFDIR || !c.row_times) {
    CheckTold(c, answer, error);
    return;
  }
  CheckEntry(c, answer, kLookupChild);
  if (c.covered) {
    CheckEmpty();
  } else {
    CheckRow();
  }
  Check(g_lookup.attr_for_no_time, "attributes-kept");
  CheckNameKept(c, S_IFDIR);
}

void ProveUnread() {
  ProveUnread({});
  ProveUnread({.directory = kRootInode, .guarded = true});
  ProveUnread({.covered = true});
  ProveUnread({.leads_to = Kind::kRefused});
  ProveUnread({.row_type = S_IFREG});
  ProveUnread({.row_times = false});
  ProveUnread({.row_failing = LookupStep::kNoRow});
  ProveUnread({.row_failing = LookupStep::kRow});
}

void ProveNames() {
  for (InodeId directory : {kRequestInode, kRootInode}) {
    for (Kind kind : {Kind::kFound, Kind::kRefused}) {
      Case c = {.directory = directory, .leads_to = kind, .type = S_IFDIR};
      ProveAnswers(c, IdOf(kind));
      Check(g_lookup.asked == (g_lookup.searches ? 0 : 1), "not-asked");
      c.guarded = true;
      ProveAnswers(c, IdOf(kind));
      c.type = S_IFREG;
      ProveAnswers(c, IdOf(kind));
      ProveFails(c, {LookupStep::kResolve, LookupStep::kReply});
      ProveMayNotWalk(c);
    }
    ProveAbsent({.directory = directory});
    ProveMayNotWalk({.directory = directory, .leads_to = Kind::kNegative});
  }
  ProveFails({.directory = kRootInode}, LookupStep::kNote);
  Case made = {.directory = kRootInode,
               .leads_to = Kind::kRefused,
               .type = S_IFDIR,
               .made = true};
  ProveAnswers(made, kLookupChildStub);
  ProveFails(made, {LookupStep::kNote, LookupStep::kEntry, LookupStep::kReply});
  // Root walks everywhere.
  ProveAnswers({.caller = 0}, kLookupChild);
  Check(g_lookup.asked == 0, "asked-for-root");
}

void Prove() {
  ProveOfItself();
  ProveOfItsParent();
  ProveRefused();
  ProveNames();
  ProveUnread();
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
