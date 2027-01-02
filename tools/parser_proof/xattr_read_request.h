// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the harnesses of a whole GETXATTR and of a whole LISTXATTR share: the
// cases, dcfs with the request, and the check of what the caller is told.
#ifndef TOOLS_PARSER_PROOF_XATTR_READ_REQUEST_H_
#define TOOLS_PARSER_PROOF_XATTR_READ_REQUEST_H_

#include <asm-generic/errno.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

enum class Object { kClosed, kOpen, kRemoved, kStub };
// kRaced: not known, and changed between the sizing of the read and the read.
enum class CacheSays { kKnows, kDoesNot, kRaced };

struct ReadCase {
  Object object = Object::kClosed;
  Room room = Room::kEnough;
  CacheSays cache = CacheSays::kKnows;
  // There is no such xattr, or none to list.
  bool gone = false;
  Step failing = Step::kNone;
  ReadStep failing_read = ReadStep::kNone;
  uid_t caller = kRequestCaller;
  bool admin = false;

  // Of a server that decides; `local`: the filesystem has none.
  bool local = false;
  bool attributes_known = true;
  bool no_acl = false;
  bool acl_known = true;
  bool sure_by_mode = false;
  bool sure_by_acl = false;

  // Of a GETXATTR: a mountpoint's name, and what the mode says of the ACL.
  bool guarded = false;
  bool known_outside = false;
  bool mode_says_all = false;

  // Of a LISTXATTR: a symlink, an object whose made ACL the cache has, and to
  // whom the filesystem lists trusted.* names, and if dcfs does not know that,
  // whether to this caller; and whether root cannot read the names.
  bool symlink = false;
  bool made_acl = false;
  TrustedNamesListedTo trusted = TrustedNamesListedTo::kAnyone;
  bool shows_trusted = false;
  bool unread = false;
};

inline constexpr InodeId kStub = -5;

// Any size that is such room for `length` bytes.
inline size_t ASize(Room room, size_t length) {
  if (room == Room::kNone) return 0;
  size_t size = Any64("size");
  Assume(size != 0 && (size < length) == (room == Room::kTooLittle));
  return size;
}

inline StoredXattr AnXattr(bool gone) {
  return {.name = {},
          .value = AnyLongValue(gone ? 0 : kLong),
          .gone = gone ? 1U : 0U};
}

// The ghosts of `c`, of an object whose mode's type is `type`. `may_ask`: the
// server alone decides whether the caller may read, and may have to be asked.
inline void AnObjectToRead(const ReadCase &c, mode_t type, bool may_ask) {
  constexpr uint32_t kAllButType = 07777;
  g_request = {};
  g_request.failing = c.failing;
  g_request.error = AnyError();
  g_request.open = c.object == Object::kOpen;
  g_request.removed = c.object == Object::kRemoved;
  g_request.stub = c.object == Object::kStub;
  g_request.caller = c.caller;
  g_request.admin = c.admin;
  g_request.mode =
      static_cast<uint16_t>(type | (Any32("permissions") & kAllButType));
  g_request.owner = Any32("owner");
  g_request.group = Any32("group");
  if (!c.attributes_known) g_request.db.attributes = Known::kNo;
  g_read = {};
  g_read.room = c.room;
  g_read.failing = c.failing_read;
  g_read.known = c.cache == CacheSays::kKnows;
  g_read.raced = c.cache == CacheSays::kRaced;
  g_read.acl = AnXattr(c.no_acl);
  g_read.acl_known = c.acl_known;
  g_read.sure_by_mode = c.sure_by_mode;
  g_read.sure_by_acl = c.sure_by_acl;
  g_read.may_ask = may_ask;
}

// dcfs and the caller's request. The context is to be made before fs() is.
class AskedRequest {
 public:
  explicit AskedRequest(const ReadCase &c)
      : AskedRequest(c.object == Object::kStub ? kStub : kRequestInode,
                     c.caller) {}
  AskedRequest(InodeId id, uid_t caller) : id_(id) {
    new (&request_.value) FuseRequest(
        NoSink(), DecodedRequest{.header = {.nodeid = static_cast<uint64_t>(id),
                                            .uid = caller},
                                 .body = {}});
  }
  Context &ctx() { return context_.get(); }
  DirCacheFS &fs() {
    new (&options_.value) DirCacheFS::Options();
    options_.value.max_held_fds = 1;
    new (&fs_.value) DirCacheFS(ctx(), options_.value, absl::UnixEpoch());
    return fs_.value;
  }
  FuseRequest &request() { return request_.value; }
  InodeId id() const { return id_; }

 private:
  XattrContext context_;
  Storage<DirCacheFS::Options> options_;
  Storage<DirCacheFS> fs_;
  Storage<FuseRequest> request_;
  InodeId id_;
};

// The error of the step that failed, or of the backing filesystem, `right`, for
// the caller.
inline void CheckError(const ReadCase &c, const absl::Status &answer,
                       int right) {
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  int error = CarriedErrno(answer);
  if (g_read.refused) {
    Check(error == right, "error");
  } else if (c.failing == Step::kGetAttr ||
             c.failing_read == ReadStep::kKnownValue) {
    Check(absl::IsInternal(answer), "error");
  } else if (c.failing == Step::kNoRow) {
    Check(error == ESTALE, "error");
  } else {
    Check(error == g_request.error, "error");
  }
}

// Whether the caller may be told of what needs the right to read the object.
inline bool MayBeTold(const ReadCase &c) {
  if (!g_read.may_ask || c.object == Object::kStub) return true;
  bool known = c.attributes_known || c.object == Object::kRemoved;
  bool sure = c.no_acl ? c.sure_by_mode : c.sure_by_acl;
  return g_read.let_in || (known && sure);
}

// Whether the caller is told no error of a step that failed, but `right`, an
// errno or 0.
inline bool IsAnswered(const ReadCase &c, const absl::Status &answer,
                       int right) {
  bool reply_fails = c.failing == Step::kReply;
  bool failed =
      g_read.failed || g_read.refused || (g_request.failed && !reply_fails);
  Check(answer.ok() == (!failed && !reply_fails), "answer");
  Check(g_request.replies == (failed ? 0 : 1), "answer");
  if (!answer.ok()) CheckError(c, answer, right);
  if (failed) return false;
  Check(MayBeTold(c), "told-though-it-may-not-read");
  Check(g_request.errnum == right, "errno");
  return true;
}

// ... and where that is 0, g_read.right.
inline void CheckTold(const ReadCase &c, const absl::Status &answer,
                      int right) {
  if (!IsAnswered(c, answer, right)) return;
  if (right != 0) {
    Check(g_read.said == Said::kNoBytes, "errno");
    return;
  }
  Check(g_read.said == (c.room == Room::kNone ? Said::kLength : Said::kBytes),
        "length-or-bytes");
  Check(g_read.length == g_read.right.size(), "length");
  Check(c.room == Room::kNone || g_read.right_bytes, "bytes");
}

inline void ForEachRoom(ReadCase c,
                        absl::FunctionRef<void(const ReadCase &)> prove) {
  for (Room room : {Room::kNone, Room::kTooLittle, Room::kEnough}) {
    c.room = room;
    prove(c);
  }
}

// Whether some case was answered, for VACUITY_ACCEPT, which looks at the end:
// what a case assumes that cannot be would leave nothing to prove after it.
// (Named proof_, as the stubs' state is.)
inline bool g_answered __asm__("proof_answered") = false;
inline void CheckEndIsReached() {
#ifdef VACUITY_ACCEPT
  Check(!g_answered, "vacuity-accept");
#endif
}

// Every object with a row or without, and what the cache may know, for any
// size.
inline void ForEachObject(ReadCase c,
                          absl::FunctionRef<void(const ReadCase &)> prove) {
  for (Object object : {Object::kClosed, Object::kOpen, Object::kRemoved}) {
    c.object = object;
    for (CacheSays cache :
         {CacheSays::kKnows, CacheSays::kDoesNot, CacheSays::kRaced}) {
      c.cache = cache;
      ForEachRoom(c, prove);
    }
  }
}

// Each step's failure.
inline void ForEachFailure(ReadCase c,
                           absl::FunctionRef<void(const ReadCase &)> prove) {
  for (Object object : {Object::kClosed, Object::kRemoved}) {
    c.object = object;
    for (Step step : {Step::kGetAttr, Step::kNoRow, Step::kCaller,
                      Step::kStatRemoved, Step::kDrop, Step::kReply}) {
      c.failing = step;
      prove(c);
    }
    c.failing = Step::kNone;
    for (uint64_t step = 1; step <= static_cast<uint64_t>(kLastReadStep);
         ++step) {
      c.failing_read = static_cast<ReadStep>(step);
      prove(c);
    }
    c.failing_read = ReadStep::kNone;
  }
  c.object = Object::kStub;
  for (Step step : {Step::kGetAttr, Step::kNoRow, Step::kReply}) {
    c.failing = step;
    prove(c);
  }
}

// Every way in which a server may come to decide, and a failure of each.
inline void ForEachDecision(absl::FunctionRef<void(const ReadCase &)> prove) {
  for (Object object : {Object::kClosed, Object::kOpen, Object::kRemoved}) {
    for (bool sure_by_acl : {false, true}) {
      for (bool acl_known : {false, true}) {
        prove({.object = object,
               .acl_known = acl_known,
               .sure_by_mode = true,
               .sure_by_acl = sure_by_acl});
      }
    }
    prove({.object = object, .no_acl = true, .sure_by_mode = true});
    prove({.object = object,
           .attributes_known = false,
           .sure_by_mode = true,
           .sure_by_acl = true});
    prove({.object = object, .caller = 0});
  }
  ForEachFailure(
      {.acl_known = false, .sure_by_mode = true, .sure_by_acl = true}, prove);
  ForEachFailure({.sure_by_mode = true}, prove);
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_READ_REQUEST_H_
