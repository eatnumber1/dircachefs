// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: GETXATTR (dcfs/dir_cache_fs_reads.cc: Getxattr, as it is,
// with ReplyAcl, ReplyDerivedXattr, ReadKnownXattr, AskToRead, AskAsCaller,
// AclOf and what they call there), for crux-llvm, over the stubs of the
// database, the backing filesystem, the server's decision and the reply
// (xattr_read_stubs.cc, xattr_request_stubs.cc).
//
// Proved, for each of the two ACLs, the ACL that dcfs makes on NFS, a user.*
// xattr, on a filesystem whose server decides and on a local one, one that the
// mount has no support for, an xattr that the server derives, and any other;
// for a file that is open in dcfs or not, a removed object and a stub; for an
// xattr that is there or not, known to the cache or not, or that changes while
// it is read; for any size; and for a failure of any one step:
// - the caller is told what the backing filesystem has, as getxattr(2) says it:
//   the length for size 0, ERANGE for too little room, else the bytes, and
//   ENODATA where there is none, or EOPNOTSUPP without support; and once a step
//   failed that the answer needs, its error;
// - of the made ACL ENODATA is said where the mode says as much;
// - where the server decides, nothing is told of a user.* xattr but to root, to
//   one whom the attributes, being known, and the ACL surely let read, and to
//   one whom the server lets; and it is asked for nothing else;
// - no request looks for its interrupt;
// - an ACL of an object that may be below a mountpoint's name is given after
//   the kernel's copy was dropped, also where that cannot be said;
// - what the cache knows is not read again; what is read is read of this
//   object, through the descriptor that dcfs has;
// - of a removed object nothing is asked of the database but, for an ACL,
//   whether it is outside every mountpoint's name, and of a stub its row alone.
//
// Not covered: a name of none of the usual kinds, of which the source's root is
// asked (dir_cache_fs_test.cc, and harness_read_calls.cc for what it answers),
// and an ACL that the mount has no support for (dir_cache_fs_test.cc); whom a
// server lets read, and what a mode says of an ACL (nfs4_acl_test.cc); what is
// recorded of a read (harness_xattr_refresh.cc); two failures; values of other
// lengths (kLong); what is logged.

#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {
namespace {

// The run takes one of these (NAME), as harness_xattr_request.cc does.
enum class Name {
  kAcl,
  kDefaultAcl,
  kMadeAcl,
  kUserOfServer,
  kUnsupported,
  kDerived,
  kOther,
};
constexpr Name kName = NAME;

// The longest name that libc++ keeps inside the string: every byte is written.
// (Of a longer one it computes the length as of a short one too, and drops it,
// which crux refuses.)
constexpr size_t kFills = 22;

std::string_view NameOf(Name name) {
  switch (name) {
    case Name::kAcl:
    case Name::kMadeAcl:
      return kAccessAcl;
    case Name::kDefaultAcl:
      return "system.posix_acl_default";
    case Name::kUserOfServer:
    case Name::kUnsupported:
      return "user.name";
    case Name::kDerived:
      return "system.nfs4_acl";
    case Name::kOther:
      return "security.other";
  }
}

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    Check(static_cast<InodeId>(ino) == kRequestInode, "drop-of-another");
    Check(g_request.replies == 0, "drop-after-the-reply");
    g_request.dropped = true;
    if (g_request.failing == Step::kDrop) return AnyErrno();
    return absl::OkStatus();
  }
};

void AnObject(const ReadCase &c) {
  AnObjectToRead(
      c, S_IFREG,
      /*may_ask=*/kName == Name::kUserOfServer && !c.local && c.caller != 0);
  g_request.name = NameOf(kName);
  g_request.derived = kName == Name::kDerived;
  g_read.size = ASize(c.room, kLong);
  // (What the mount has no support for no object has.)
  g_read.xattr = AnXattr(c.gone || kName == Name::kUnsupported);
  g_read.right = g_read.xattr.value.view();
  if (kName == Name::kMadeAcl) {
    g_read.acl = g_read.xattr;
    g_read.acl_known = g_read.known;
  }
  g_read.known_outside = c.known_outside;
  g_read.mode_says_all = c.mode_says_all;
}

// The errno that getxattr(2) says where every step succeeds, or 0.
int RightErrno(const ReadCase &c) {
  if (c.object == Object::kStub) return ENODATA;
  if (kName == Name::kUnsupported) return EOPNOTSUPP;
  if (c.gone) return ENODATA;
  if (kName == Name::kMadeAcl && c.mode_says_all) return ENODATA;
  if (c.room == Room::kTooLittle) return ERANGE;
  return 0;
}

// The kernel keeps no ACL of an object that may be below a mountpoint's name.
void CheckDropped(const ReadCase &c) {
  bool may_be_below = c.guarded && !c.known_outside;
  if (g_request.dropped) Check(may_be_below, "dropped-for-nothing");
  if (g_request.replies != 0 && c.object != Object::kStub) {
    Check(g_request.dropped || !may_be_below, "not-dropped");
  }
}

void ProveRequest(const ReadCase &c) {
  if (!IsOfThisRun()) return;
  AssertMayWaitForDisk();
  Request state;
  AnObject(c);
  AskedRequest asked(c);
  Context &ctx = asked.ctx();
  Kernel kernel;
  ctx.kernel_cache = &kernel;
  if (c.guarded) ctx.mountpoints.names.insert(std::string(kFills, 'm'));
  ctx.filesystem.nfs4_acls =
      kName == Name::kMadeAcl || kName == Name::kUserOfServer;
  // (As an NFS mount does; of the ACLs only the made one is on one.)
  ctx.filesystem.checks_the_requester =
      !c.local && kName != Name::kAcl && kName != Name::kDefaultAcl;
  if (kName == Name::kDerived) ctx.filesystem.derived_xattrs = "system.nfs4_";
  if (kName == Name::kUnsupported) ctx.unsupported_xattrs = {"user."};

  absl::Status answer = asked.fs().Getxattr(state, asked.request(), asked.id(),
                                            g_request.name, g_read.size);

  CheckTold(c, answer, RightErrno(c));
  CheckDropped(c);
  Said said = kName == Name::kUnsupported ? Said::kNoBytes : Said::kBytes;
  if (answer.ok() && c.object != Object::kStub && g_read.said == said) {
    g_answered = true;
  }
}

void Prove() {
  ForEachObject({}, ProveRequest);
  ForEachObject({.gone = true}, ProveRequest);
  ProveRequest({.object = Object::kStub});
  ForEachFailure({.cache = CacheSays::kDoesNot}, ProveRequest);
  ForEachFailure({.cache = CacheSays::kKnows}, ProveRequest);
  if (kName == Name::kAcl || kName == Name::kDefaultAcl) {
    for (bool known_outside : {false, true}) {
      ForEachObject({.guarded = true, .known_outside = known_outside},
                    ProveRequest);
    }
    ForEachFailure({.cache = CacheSays::kDoesNot, .guarded = true},
                   ProveRequest);
  }
  if (kName == Name::kMadeAcl) {
    ForEachObject({.mode_says_all = true}, ProveRequest);
    // (Not for every size: that takes crux far longer.)
    for (Object object : {Object::kClosed, Object::kRemoved}) {
      for (bool known_outside : {false, true}) {
        ProveRequest({.object = object,
                      .guarded = true,
                      .known_outside = known_outside});
      }
      ProveRequest({.object = object,
                    .cache = CacheSays::kDoesNot,
                    .failing_read = ReadStep::kKnownOutside,
                    .guarded = true});
    }
  }
  if (kName == Name::kUserOfServer) {
    ForEachRoom({.local = true}, ProveRequest);
    ForEachDecision(ProveRequest);
  }
  CheckEndIsReached();
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
