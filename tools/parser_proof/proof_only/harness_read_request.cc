// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: READLINK, STATFS, OPENDIR, FSYNCDIR and ACCESS
// (dcfs/dir_cache_fs.cc, as they are, with RequireAttr, RequireAttrOrRemoved,
// AskToRead and AskAsCaller there), for crux-llvm, over the stubs of the
// database, the backing filesystem, the server's decision and the reply
// (read_request_stubs.cc, xattr_read_stubs.cc, xattr_request_stubs.cc).
//
// Proved, for an object with a row, whose attributes are known or not, a
// removed object and a stub, and for a failure of any one step, with any errno:
// - once a step failed that the answer needs, the caller is told its errno, and
//   ESTALE of a nodeid with no row; a failure of any other step is told nobody;
// - READLINK answers the symlink's target. One that the cache knows is not read
//   again; one that it does not is handed to be recorded, as a fill that began
//   before the read. The access time is stamped once, but for a removed
//   symlink, which is read itself. Of an object that is no symlink it answers
//   an error;
// - STATFS answers what the source filesystem says of itself;
// - OPENDIR answers ENOTDIR of an object that is no directory, and where a
//   server decides, opens none for one whom neither the known attributes and
//   the ACL surely let read nor the server lets. The kernel keeps no listing
//   of one that it opens;
// - FSYNCDIR syncs once, as fdatasync(2) or fsync(2) as it is asked, and
//   answers no error only once the directory is synced and after that the cache
//   durable; an open directory is told of an earlier write that failed, from
//   where its open was; and a failure that the kernel tells once is marked in
//   the row;
// - READLINK, OPENDIR and FSYNCDIR of a stub are refused;
// - where the row's attributes are unknown, the type, the mode and the owner
//   that decide are those that the object has now, not the row's;
// - ACCESS is denied, of any object and for any mask;
// - of a removed object nothing is asked of the database.
//
// Not covered: how the attributes are read again (FreshAttr) and the access
// time stamped (StampAtime); a mountpoint; whom a server lets read
// (nfs4_acl_test.cc); two failures; targets of another length; what is logged.

#include <asm-generic/errno.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <initializer_list>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/read_request_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {
namespace {

// The run takes one of these (REQUEST).
enum class Handler { kReadlink, kStatfs, kOpendir, kFsyncdir, kAccess };
constexpr Handler kRequest = REQUEST;

struct Case {
  ReadCase read = {};
  OwnStep failing = OwnStep::kNone;
  // The object is none of the request's type.
  bool other_type = false;
  // Of a READLINK.
  bool target_known = false;
  // Of an FSYNCDIR: beside what is asked for, whether the directory is open in
  // dcfs, and whether an earlier write of it failed that nobody was told of.
  bool datasync = false;
  bool tells_once = false;
  bool open_directory = false;
  bool untold = false;
};

mode_t TypeOf(const Case &c) {
  if (c.other_type) return S_IFREG;
  return kRequest == Handler::kReadlink ? S_IFLNK : S_IFDIR;
}

bool ServerDecides(const Case &c) {
  return kRequest == Handler::kOpendir && !c.read.local;
}

// The ghosts of `c`.
void AnObject(const Case &c) {
  AnObjectToRead(c.read, TypeOf(c), ServerDecides(c) && c.read.caller != 0);
  // A row with unknown attributes says another type, and any mode and owner.
  Case other = c;
  other.other_type = !c.other_type;
  g_request.row_is_old = !c.read.attributes_known;
  g_request.old_mode = static_cast<uint16_t>(
      TypeOf(other) | (Any32("old-mode") & static_cast<uint32_t>(ALLPERMS)));
  g_request.old_owner = Any32("old-owner");
  g_request.old_group = Any32("old-group");
  g_own = {};
  g_own.failing = c.failing;
  g_own.target = AnXattr(/*gone=*/false);
  g_own.target_known = c.target_known;
  g_own.blocks = Any64("blocks");
  g_own.datasync = c.datasync;
  g_own.tells_once = c.tells_once;
  if (c.untold) g_own.untold = AnyError();
}

absl::Status Ask(const Case &c, AskedRequest &asked, DirCacheFS &fs,
                 uint64_t handle) {
  AssertMayWaitForDisk();
  Request state;
  switch (kRequest) {
    case Handler::kReadlink:
      return fs.Readlink(state, asked.request(), asked.id());
    case Handler::kStatfs:
      return fs.Statfs(state, asked.request(), asked.id());
    case Handler::kOpendir:
      return fs.Opendir(state, asked.request(), asked.id(), OpendirRequest{});
    case Handler::kFsyncdir:
      return fs.Fsyncdir(state, asked.request(), asked.id(),
                         {.fh = handle, .datasync = c.datasync});
    case Handler::kAccess:
      return fs.Access(asked.request(), asked.id(),
                       static_cast<int>(Any32("mask")));
  }
}

// What dcfs answers in `c`.
absl::Status Answer(const Case &c) {
  AssertMayWaitForDisk();
  Request state;
  AskedRequest asked(c.read);
  asked.ctx().filesystem.checks_the_requester = ServerDecides(c);
  DirCacheFS &fs = asked.fs();
  uint64_t handle = 0;
  if (c.open_directory) {
    AnObject({});
    Check(fs.Opendir(state, asked.request(), asked.id(), OpendirRequest{}).ok(),
          "opened-before");
    handle = g_own.handle;
  }
  AnObject(c);
  return Ask(c, asked, fs, handle);
}

// The errno of what fails in `c`.
int ErrorOf(const Case &c) {
  if (c.read.failing == Step::kNoRow) return ESTALE;
  if (c.read.failing == Step::kGetAttr || c.other_type ||
      c.failing == OwnStep::kKnownTarget ||
      c.failing == OwnStep::kMakeDurable) {
    return StatusToErrno(Cannot());
  }
  if (c.untold && c.failing == OwnStep::kNone) return g_own.untold;
  return g_request.error;
}

// A step of `c` fails that the answer needs: the caller is told so.
void ProveFails(const Case &c) {
  absl::Status answer = Answer(c);
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  int replies = c.read.failing == Step::kReply ? 1 : 0;
  Check(!answer.ok() && g_request.replies == replies, "answer");
  Check(StatusToErrno(answer) == ErrorOf(c), "another-errno");
}
void ProveFails(Case c, std::initializer_list<Step> steps) {
  for (Step step : steps) {
    c.read.failing = step;
    ProveFails(c);
  }
}
void ProveFails(Case c, OwnStep step) {
  c.failing = step;
  ProveFails(c);
}

// `c` is replied to, with `right`.
void ProveReplies(const Case &c, int right = 0) {
  absl::Status answer = Answer(c);
  Check(answer.ok() && g_request.replies == 1, "answer");
  Check(g_request.errnum == right, "errno");
  Check(!g_request.refused, "refused");
  g_answered = true;
}

void ProveStubIsRefused() {
  absl::Status answer = Answer({.read = {.object = Object::kStub}});
  Check(answer.ok() && g_request.replies == 1, "answer");
  Check(g_request.refused, "a-stub-as-any-other");
}

void ProveTarget(const Case &c) {
  ProveReplies(c);
  bool removed = c.read.object == Object::kRemoved;
  Check(g_own.told_target, "another-target");
  Check(g_own.stamps == (removed ? 0 : 1), "stamps");
  Check(g_own.recorded == (!removed && !c.target_known),
        "not-handed-to-be-recorded");
}

void ProveReadlink() {
  for (bool attributes_known : {false, true}) {
    ReadCase read = {.attributes_known = attributes_known};
    ProveTarget({.read = read, .target_known = true});
    ProveTarget({.read = read});
    ProveTarget({.read = read, .failing = OwnStep::kRecordTarget});
    ProveFails({.read = read}, OwnStep::kReadTarget);
    ProveFails({.read = read, .other_type = true});
  }
  ProveFails({}, {Step::kNoRow, Step::kGetAttr, Step::kReply});
  ProveFails({.target_known = true}, {Step::kReply});
  ProveFails({}, OwnStep::kKnownTarget);
  ProveFails({.read = {.attributes_known = false}}, OwnStep::kReadAttributes);

  Case removed = {.read = {.object = Object::kRemoved}};
  ProveTarget(removed);
  ProveFails(removed, OwnStep::kReadTarget);
  ProveFails(removed, {Step::kReply});
  ProveStubIsRefused();
}

void ProveStatfs() {
  for (Object object : {Object::kClosed, Object::kRemoved, Object::kStub}) {
    Case c = {.read = {.object = object}};
    ProveReplies(c);
    Check(g_own.told_size, "another-size");
    ProveFails(c, OwnStep::kStatFilesystem);
    ProveFails(c, {Step::kReply});
    if (object == Object::kRemoved) {
      ProveFails(c, {Step::kStatRemoved});
    } else {
      ProveFails(c, {Step::kNoRow, Step::kGetAttr});
    }
  }
}

// Whoever asks, and whatever decides.
void ProveDecision(const ReadCase &c) {
  // (A stub's refusal is DirCacheFS::RefuseStub's own.)
  if (c.object == Object::kStub) return;
  absl::Status answer = Answer({.read = c});
  ReadCase known = c;
  known.attributes_known = c.attributes_known || g_own.attributes_filled;
  bool answered = IsAnswered(known, answer, 0);
  Check(!g_request.refused, "refused");
  Check(g_own.opened == answered || c.failing == Step::kReply, "opened");
  if (answered) g_answered = true;
}

void ProveOpendir() {
  ForEachDecision(ProveDecision);
  for (bool local : {false, true}) {
    for (Object object : {Object::kClosed, Object::kRemoved}) {
      ReadCase read = {.object = object, .local = local};
      ProveReplies({.read = read, .other_type = true}, ENOTDIR);
      Check(!g_own.opened, "opened");
    }
    ReadCase read = {.local = local};
    ProveFails({.read = read}, {Step::kNoRow, Step::kGetAttr});
    read.attributes_known = false;
    ProveFails({.read = read}, OwnStep::kReadAttributes);
  }
  ReadCase removed = {.object = Object::kRemoved, .local = true};
  ProveFails({.read = removed}, {Step::kStatRemoved, Step::kReply});
  ProveDecision({.local = true});
  ProveStubIsRefused();
}

void ProveSynced(const Case &c) {
  ProveReplies(c);
  Check(g_own.syncs == 1 && g_own.durables == 1, "answered-before-durable");
  Check(g_own.marks == 0, "marked");
}

void ProveSyncOf(const Case &c) {
  ProveSynced(c);
  ProveFails(c, OwnStep::kMakeDurable);
  ProveFails(c, {Step::kReply});
  ProveFails(c, OwnStep::kSync);
  bool has_row = c.read.object != Object::kRemoved;
  Check(g_own.marks == (has_row && c.tells_once ? 1 : 0), "marked");
}

void ProveFsyncdir() {
  for (bool datasync : {false, true}) {
    for (bool tells_once : {false, true}) {
      Case c = {.datasync = datasync, .tells_once = tells_once};
      ProveSyncOf(c);
      // (Of a write error that nobody may be told of here.)
      c.untold = true;
      ProveSynced(c);
      c.open_directory = true;
      ProveFails(c);
      ProveFails(c, OwnStep::kSync);
      c.untold = false;
      ProveSyncOf(c);
      c.read.object = Object::kRemoved;
      ProveSyncOf(c);
    }
  }
  ProveFails({}, {Step::kNoRow, Step::kGetAttr});
  ProveStubIsRefused();
}

void ProveAccess() {
  for (Object object : {Object::kClosed, Object::kRemoved, Object::kStub}) {
    Case c = {.read = {.object = object}};
    ProveReplies(c, EACCES);
    ProveFails(c, {Step::kReply});
  }
}

void Prove() {
  switch (kRequest) {
    case Handler::kReadlink:
      ProveReadlink();
      break;
    case Handler::kStatfs:
      ProveStatfs();
      break;
    case Handler::kOpendir:
      ProveOpendir();
      break;
    case Handler::kFsyncdir:
      ProveFsyncdir();
      break;
    case Handler::kAccess:
      ProveAccess();
      break;
  }
  CheckEndIsReached();
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
