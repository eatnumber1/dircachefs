// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole GETATTR (dcfs/dir_cache_fs_reads.cc, as it is, with EntryFor,
// EntryForAttr, MountpointEntry, RequireAttr, RequireAttrOrRemoved, FreshAttr,
// ReadAttr, ReadAttrOfSource, UnseenFdOf, ReplyTimeoutFor and AttrTimeoutFor
// there, and WithStatx and StatOf of metadata_cache.cc), for crux-llvm, over
// the stubs of the database, the backing filesystem and the reply
// (getattr_stubs.cc).
//
// Proved, for an object with a row that is closed, open, open for writing, or
// written, with its descriptor held or not, a removed one, a boundary's stub,
// and one that a mountpoint covers; for any mode, owner, size, device and link
// count, in the row and now; and for a failure of any one step, with any errno:
// - once a step failed that the answer needs, the caller is told its errno,
//   ESTALE of a nodeid with no row, also of a row that goes during the read;
// - attributes that the cache knows are answered from it, and nothing is read;
//   unknown ones, and a removed object's, are read once, and what is read is
//   what is answered, though it could not be recorded;
// - they are read by the descriptor of an open or a held file, by handle with
//   nothing recorded where the kernel may store to the file unseen, and else
//   into the row;
// - the access time that dcfs keeps of a directory or a symlink is answered if
//   it is the later one; times that are no times are answered as they were
//   read;
// - the kernel may keep the answer for ever, and not at all if the object is
//   open for writing or was written, may else change unseen, is removed or
//   covered, may be below a mountpoint, also if that cannot be told, may show
//   another owner, or has times that are no times;
// - a covered directory shows its number, mode and owner, and is empty;
// - times that are no times are told, once, with the inode, if a line may come
//   now, and an answer logs nothing else.
//
// Not covered: a stub's own attributes (StubEntry), of which only the error and
// the reply are; when an owner may show otherwise (OwnerMayShowOtherwise); a
// cache that missed removals; a row with no times; a root with no row, which is
// not ESTALE; that a placeholder which nobody holds goes again
// (SettlePlaceholder); birth times; what is logged of a failure.

#include <asm-generic/errno.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_holds.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/getattr_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {
namespace {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct HoldsTag {};
constexpr auto MemberOf(HoldsTag);
template struct Expose<HoldsTag, &DirCacheFS::holds_>;
struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &DirCacheFS::written_>;

// kHeld, kWritten: closed since it was written, with its descriptor or without.
enum class What {
  kClosed,
  kOpen,
  kOpenForWriting,
  kHeld,
  kWritten,
  kRemoved,
  kStub,
};

// The longest name that libc++ keeps inside the string: every byte is written.
// (Of a longer one it computes the length as of a short one too, and drops it,
// which crux refuses.)
constexpr size_t kMountpointName = 22;

// The links of a row that has none (metadata_cache.cc), whose access time is no
// stamp of dcfs's.
constexpr uint64_t kNoLinksKnown = UINT32_MAX;

struct Case {
  What what = What::kClosed;
  bool known = false;
  mode_t type = S_IFREG;
  GetattrStep failing = GetattrStep::kNone;
  // A mountpoint covers it; there is a mountpoint; a dead mount's holder may
  // write it.
  bool covered = false;
  bool guarded = false;
  bool dead_held = false;
  bool no_times = false;
};

GhostAttrs AnyAttrs(mode_t type) {
  GhostAttrs any;
  any.mode = type | (Any32("permissions") & static_cast<uint32_t>(ALLPERMS));
  any.links = Any32("links");
  any.owner = Any32("owner");
  any.group = Any32("group");
  any.size = static_cast<off_t>(Any64("size"));
  any.blocks = static_cast<blkcnt_t>(Any64("blocks"));
  any.block_size = Any32("block-size");
  any.major = Any32("major");
  any.minor = Any32("minor");
  // Any second of the first 136 years, and other nanoseconds for each, so that
  // no time is taken for another.
  any.atime = {.seconds = Any32("atime"), .nanoseconds = 0};
  any.mtime = {.seconds = Any32("mtime"), .nanoseconds = 1};
  any.ctime = {.seconds = Any32("ctime"), .nanoseconds = 2};
  return any;
}

constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = ": the backing reports a time that is no time"},
});

void AnObject(const Case &c) {
  g_getattr = {};
  g_getattr.failing = c.failing;
  g_getattr.error = StatusToErrno(AnyErrno());
  g_getattr.known = c.known;
  g_getattr.row = AnyAttrs(c.type);
  g_getattr.now = AnyAttrs(c.type);
  if (c.no_times) {
    g_getattr.now.mtime.nanoseconds =
        absl::ToInt64Nanoseconds(absl::Seconds(1));
  }
  g_getattr.number = Any64("number");
  g_getattr.open = c.what == What::kOpen || c.what == What::kOpenForWriting;
  g_getattr.held = c.what == What::kHeld;
  g_getattr.removed = c.what == What::kRemoved;
  g_getattr.stored_unseen = Either("stored-unseen");
  g_getattr.suspect = Either("suspect");
  g_getattr.owner_may_differ = Either("owner-may-differ");
  g_getattr.outside = Either("outside");
  g_getattr.unnamed_rows = Either("unnamed-rows");
  g_getattr.may_warn = Either("may-warn");
  g_log = {.named = kLines};
}

absl::Status Answer(const Case &c, bool files_unseen) {
  AssertMayWaitForDisk();
  Request state;
  AskedRequest asked(
      {.object = c.what == What::kStub ? Object::kStub : Object::kClosed});
  Context &ctx = asked.ctx();
  ctx.files_unseen = files_unseen;
  if (c.guarded) {
    ctx.mountpoints.names.insert(std::string(kMountpointName, 'm'));
  }
  if (c.covered) ctx.mountpoints.ids.try_emplace(asked.id());
  if (c.dead_held) ctx.dead_held.insert(asked.id());
  AnObject(c);
  ctx.unnamed_rows = g_getattr.unnamed_rows;
  DirCacheFS &fs = asked.fs();
  if (c.what == What::kOpenForWriting) {
    (fs.*MemberOf(HoldsTag()))
        .BeginWriting(AnswerMark(ctx.answers, asked.id()), asked.id());
  }
  if (c.what == What::kHeld || c.what == What::kWritten) {
    (fs.*MemberOf(WrittenTag()))
        .Add(AnswerMark(ctx.answers, asked.id()), asked.id());
  }
  return fs.Getattr(state, asked.request(), asked.id());
}

int ErrorOf(const Case &c) {
  switch (c.failing) {
    case GetattrStep::kNoRow:
    case GetattrStep::kRowGoneMeanwhile:
      return ESTALE;
    case GetattrStep::kRow:
    case GetattrStep::kRowMeanwhile:
      return StatusToErrno(Cannot());
    case GetattrStep::kNone:
    case GetattrStep::kRead:
    case GetattrStep::kRecord:
    case GetattrStep::kStub:
    case GetattrStep::kOutside:
    case GetattrStep::kReply:
      return g_getattr.error;
  }
}

void ProveFails(Case c, GetattrStep step) {
  if (!IsOfPart<PART, PARTS>()) return;
  c.failing = step;
  absl::Status answer = Answer(c, false);
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  Check(!answer.ok(), "answer");
  Check(g_getattr.replies == (step == GetattrStep::kReply ? 1 : 0), "replies");
  Check(StatusToErrno(answer) == ErrorOf(c), "another-errno");
}

bool Shows(const struct timespec &told, const GhostTime &time) {
  return told.tv_sec == time.seconds && told.tv_nsec == time.nanoseconds;
}

void CheckOwnerAndMode(const GhostAttrs &right) {
  const struct stat &told = g_getattr.told;
  Check(told.st_ino == g_getattr.number, "another-number");
  Check(told.st_mode == right.mode, "another-mode");
  Check(told.st_uid == right.owner && told.st_gid == right.group,
        "another-owner");
}

void CheckEmpty() {
  const struct stat &told = g_getattr.told;
  Check(told.st_nlink == 2 && told.st_size == 0 && told.st_blocks == 0,
        "covered-not-empty");
  Check(Shows(told.st_mtim, {}) && Shows(told.st_atim, {}) &&
            Shows(told.st_ctim, {}),
        "covered-with-times");
}

void CheckTimes(const Case &c, const GhostAttrs &right) {
  const struct stat &told = g_getattr.told;
  Check(Shows(told.st_mtim, right.mtime), "another-mtime");
  Check(Shows(told.st_ctim, right.ctime), "another-ctime");
  GhostTime atime = right.atime;
  // (Both are so many seconds and the same nanoseconds.)
  bool dcfs_keeps_it =
      !c.no_times && !S_ISREG(c.type) && g_getattr.row.links != kNoLinksKnown;
  if (dcfs_keeps_it) {
    atime.seconds = std::max(atime.seconds, g_getattr.row.atime.seconds);
  }
  Check(Shows(told.st_atim, atime), "another-atime");
}

ReadBy RightRead(const Case &c) {
  if (c.what == What::kRemoved) return ReadBy::kRemovedFd;
  if (c.known) return ReadBy::kNothing;
  if (g_getattr.open) return ReadBy::kOpenFd;
  if (c.what == What::kHeld) return ReadBy::kHeldFd;
  return g_getattr.stored_unseen ? ReadBy::kHandle : ReadBy::kFill;
}

void CheckRead(const Case &c) {
  ReadBy right = RightRead(c);
  Check(g_getattr.read_by == right, "read-by");
  Check(g_getattr.reads == (right == ReadBy::kNothing ? 0 : 1), "reads");
  if (c.failing == GetattrStep::kRecord && right == ReadBy::kFill) {
    Check(g_getattr.noted, "not-noted");
  }
}

void CheckLog(const Case &c) {
  bool said = c.no_times && g_getattr.reads > 0 && g_getattr.may_warn;
  Check(g_log.lines[0].times == (said ? 1 : 0), "bad-times-not-said");
  Check(!said || g_log.lines[0].number == kRequestInode,
        "line-of-another-inode");
  Check(g_log.others == 0, "another-line");
}

void CheckKept(const Case &c, bool files_unseen) {
  bool raw = c.no_times && g_getattr.reads > 0;
  bool may_write = c.what == What::kOpenForWriting || c.what == What::kHeld ||
                   c.what == What::kWritten || c.dead_held;
  bool below = (c.guarded || g_getattr.unnamed_rows) &&
               (!g_getattr.outside || c.failing == GetattrStep::kOutside);
  bool unseen = may_write || below || g_getattr.suspect ||
                (files_unseen && S_ISREG(c.type));
  bool asked_again = raw || unseen || c.covered || g_getattr.owner_may_differ ||
                     c.what == What::kRemoved;
  Check(g_getattr.told_for_no_time == asked_again, "kept");
  Check(g_getattr.told_for_ever == !asked_again, "kept");
}

void ProveAnswered(const Case &c) {
  if (!IsOfPart<PART, PARTS>()) return;
  bool files_unseen = Either("files-unseen");
  absl::Status answer = Answer(c, files_unseen);
  Check(answer.ok() && g_getattr.replies == 1, "answer");
  CheckRead(c);
  CheckLog(c);
  const GhostAttrs &right = g_getattr.reads > 0 ? g_getattr.now : g_getattr.row;
  CheckOwnerAndMode(right);
  CheckKept(c, files_unseen);
  if (c.covered) {
    CheckEmpty();
    return;
  }
  Check(g_getattr.told.st_nlink == right.links &&
            g_getattr.told.st_size == right.size &&
            g_getattr.told.st_blocks == right.blocks &&
            g_getattr.told.st_blksize == right.block_size,
        "another-size");
  Check(g_getattr.told.st_rdev == makedev(static_cast<uint32_t>(right.major),
                                          static_cast<uint32_t>(right.minor)),
        "another-device");
  CheckTimes(c, right);
}

void ProveAnswers() {
  for (What what : {What::kClosed, What::kOpen, What::kOpenForWriting,
                    What::kHeld, What::kWritten, What::kRemoved}) {
    for (bool known : {false, true}) {
      if (known && what == What::kRemoved) continue;
      Case c = {.what = what, .known = known};
      ProveAnswered(c);
      c.guarded = true;
      ProveAnswered(c);
      c.guarded = false;
      c.dead_held = true;
      ProveAnswered(c);
      c.dead_held = false;
      c.no_times = true;
      ProveAnswered(c);
    }
  }
  ProveAnswered({.failing = GetattrStep::kRecord});
  ProveAnswered({.failing = GetattrStep::kOutside, .guarded = true});
  ProveAnswered({.what = What::kRemoved, .type = S_IFDIR});
  for (bool known : {false, true}) {
    ProveAnswered({.known = known, .type = S_IFDIR});
    ProveAnswered({.known = known, .type = S_IFLNK});
    ProveAnswered({.known = known, .type = S_IFDIR, .covered = true});
  }
}

void ProveFailures() {
  for (What what : {What::kClosed, What::kOpen, What::kHeld}) {
    Case c = {.what = what};
    for (GetattrStep step : {GetattrStep::kNoRow, GetattrStep::kRow,
                             GetattrStep::kRead, GetattrStep::kRowGoneMeanwhile,
                             GetattrStep::kRowMeanwhile, GetattrStep::kReply}) {
      ProveFails(c, step);
    }
  }
  for (GetattrStep step :
       {GetattrStep::kNoRow, GetattrStep::kRow, GetattrStep::kReply}) {
    ProveFails({.known = true}, step);
    ProveFails({.known = true, .type = S_IFDIR, .covered = true}, step);
  }
  ProveFails({.type = S_IFDIR, .covered = true}, GetattrStep::kRead);
  ProveFails({.what = What::kRemoved}, GetattrStep::kRead);
  ProveFails({.what = What::kRemoved}, GetattrStep::kReply);
  for (bool covered : {false, true}) {
    Case stub = {.what = What::kStub, .type = S_IFDIR, .covered = covered};
    ProveFails(stub, GetattrStep::kStub);
    ProveFails(stub, GetattrStep::kReply);
  }
}

void ProveStub() {
  Case stub = {.what = What::kStub, .type = S_IFDIR};
  absl::Status answer = Answer(stub, false);
  Check(answer.ok() && g_getattr.replies == 1, "answer");
  Check(g_getattr.reads == 0, "reads");
  CheckOwnerAndMode(g_getattr.now);
  stub.covered = true;
  answer = Answer(stub, false);
  Check(answer.ok() && g_getattr.replies == 1, "answer");
  CheckOwnerAndMode(g_getattr.now);
  CheckEmpty();
}

void Prove() {
  ProveAnswers();
  ProveFailures();
  if (IsOfPart<PART, PARTS>()) ProveStub();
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
