// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The changes of an xattr on the backing filesystem (dcfs/backing.cc: SetXattr
// and RemoveXattr, and SetXattrFd and RemoveXattrFd for a removed file, as they
// are, with ApplyXattrOp and the switch to the caller), for crux-llvm, over
// the stubs of the calls (xattr_stubs.cc, xattr_change_stubs.cc).
//
// Proved, for a file of any type, with an open descriptor of it or without, for
// the access ACL and for any name of two bytes, any value of 24 bytes (kLong;
// the first and the last are any), or none after the change, and any flags, and
// for a failure of any one call with any errno:
// - the xattr is changed once, and not after a call before it failed, with the
//   name, value and flags of the request, as the caller; the access ACL is set
//   with CAP_FSETID exactly where the caller holds it over the inode;
// - it is changed by the open descriptor where there is one, by one opened anew
//   for another regular file or directory, and by its path for a special file,
//   which is never opened; what was opened here is closed, and what was given
//   is not;
// - the answer is OK exactly if the xattr was changed, else the failed call's
//   errno;
// - what is read back, for phase 3 to record, is what the object has after the
//   change, whatever the backing made of the value: never the old value or the
//   one asked for. If it cannot be read, that is the read's errno.
//
// Not covered: how OpenNode finds the object, which is a stub here; that the
// kernel's calls do what the stubs do; another change between this one and its
// read back, which the record's guards are for (RecordPhase3Xattr); an open
// descriptor that is on another file.

#include <linux/capability.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

#ifdef REMOVE
constexpr bool kRemove = true;
#else
constexpr bool kRemove = false;
#endif

// The run takes one of these (BY). How the object is named: by its inode, with
// an open descriptor of it or without, or, once its name is gone, by a
// descriptor alone.
enum class By { kInode, kInodeAndFd, kFdAlone };

// What is opened anew, and any of the other five types, which is not.
enum class Kind { kRegular, kDirectory, kSpecial };

struct Case {
  Kind kind = Kind::kRegular;
  By by = By::kInode;
  bool acl = false;
  // The object after the change.
  bool gone = false;
  size_t length = kLong;
  int failing = -1;
};

mode_t TypeOf(Kind kind) {
  if (kind == Kind::kRegular) return S_IFREG;
  if (kind == Kind::kDirectory) return S_IFDIR;
  mode_t special = Any32("type") & S_IFMT;
  Assume(special != S_IFREG && special != S_IFDIR);
  return special;
}

void ARequest(const Case &c) {
  g_xattr = {};
  g_xattr.count = 1;
  StoredXattr &stored = g_xattr.xattrs[0];
  stored.name = c.acl ? KnownName("system.posix_acl_access") : AnyName(2);
  stored.value = AnyLongValue(kLong);
  g_xattr.failing = c.failing;
  g_xattr.error = AnyError();
  g_xattr.has_caller = true;

  g_xattr_change = {};
  g_xattr_change.remove = kRemove;
  g_xattr_change.name = stored.name;
  g_xattr_change.value = AnyLongValue(kLong);
  g_xattr_change.flags = static_cast<int>(Any32("flags"));
  g_xattr_change.type = TypeOf(c.kind);
  g_xattr_change.after = {.name = stored.name,
                          .value = AnyLongValue(c.gone ? 0 : c.length),
                          .gone = c.gone ? 1U : 0U};
}

struct Answer {
  absl::Status status;
  // A set's alone.
  std::optional<XattrReadBack> read_back;
};

Answer Ask(const Credentials &caller, By by) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  std::string_view name = g_xattr_change.name.view();
  std::string_view value = g_xattr_change.value.view();
  int flags = g_xattr_change.flags;
  // (Only passed on here. Which one it is: the proofs of the requests.)
  Storage<Mutation> mutation;
  if (by == By::kFdAlone) {
    FileDescriptor fd = NumberedFd(kPathFd);
    absl::Status status =
        kRemove ? RemoveXattrFd(mutation.value, caller, fd, name)
                : SetXattrFd(mutation.value, caller, fd, name, value, flags);
    Check(!g_xattr_change.closed[kPathFd], "closed-the-given");
    return {.status = status, .read_back = std::nullopt};
  }
  XattrContext ctx;
  std::optional<FileDescriptor> open;
  if (by == By::kInodeAndFd) open = NumberedFd(kOpenFd);
  Answer answer;
  if (kRemove) {
    answer.status = RemoveXattr(ctx.get(), state, mutation.value, caller,
                                kXattrInode, name, open);
  } else {
    absl::StatusOr<XattrReadBack> set =
        SetXattr(ctx.get(), state, mutation.value, caller, kXattrInode, name,
                 value, flags, open);
    answer.status = set.status();
    if (set.ok()) answer.read_back = *std::move(set);
  }
  Check(!g_xattr_change.closed[kOpenFd], "closed-the-given");
  return answer;
}

void CheckStored(absl::optional_ref<const std::string> stored) {
  const StoredXattr &after = g_xattr.xattrs[0];
  bool none = after.gone != 0 || g_xattr.failed == FailedCall::kValue;
  Check(stored.has_value() == !none, "read-back");
  if (none || !stored.has_value()) return;
  Check(*stored == after.value.view(), "read-back");
}

void CheckReadBack(const XattrReadBack &read_back) {
  // (No planted mistake shows this one: where the read is made there is no
  // caller to switch to.)
  Check(!g_xattr.read_as_caller, "read-back-as-the-caller");
  if (g_xattr.failed == FailedCall::kValue && g_xattr.error != ENODATA &&
      g_xattr.error != ENOTSUP) {
    Check(!read_back.ok(), "read-back-though-unread");
    if (read_back.ok()) return;
    Check(CarriedErrno(read_back.status()) == g_xattr.error, "read-back-errno");
    return;
  }
  Check(read_back.ok(), "not-read-back");
  if (read_back.ok()) CheckStored(*read_back);
}

XattrFd TheWayTo(const Case &c) {
  if (c.kind == Kind::kSpecial) return kPathFd;
  return c.by == By::kInodeAndFd ? kOpenFd : kReopenedFd;
}

void ProveChange(const Case &c) {
  ARequest(c);
  Credentials caller = XattrCaller();
  caller.cap_fsetid_wrt_inode = Either("cap-fsetid");

  Answer answer = Ask(caller, c.by);

  for (XattrFd fd : {kPathFd, kReopenedFd}) {
    Check(!g_xattr_change.opened[fd] || g_xattr_change.closed[fd], "left-open");
  }
  Check(g_xattr_change.changes <= 1, "changed-twice");
  Check(answer.status.ok() == (g_xattr_change.changes == 1), "answer");
  if (!answer.status.ok()) {
    Check(CarriedErrno(answer.status) == g_xattr.error, "errno");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  // Nothing before the change was tried again after a failure.
  bool a_call_failed = c.failing >= 0 && g_xattr.calls > c.failing;
  Check(!a_call_failed || g_xattr.failed == FailedCall::kValue, "tried-again");
  Check(g_xattr_change.changed_by == TheWayTo(c), "changed-by");
  bool decides = c.acl && !kRemove;
  uint64_t raised =
      decides && caller.cap_fsetid_wrt_inode ? uint64_t{1} << CAP_FSETID : 0;
  Check(g_xattr.required.ToKernel() == raised, "capabilities");
  Check(g_xattr.root == (decides && !caller.cap_fsetid_wrt_inode
                             ? RootCapabilities::kTheDaemonsButCapFsetid
                             : RootCapabilities::kTheDaemons),
        "root-capabilities");
  if (answer.read_back.has_value()) CheckReadBack(*answer.read_back);
}

void Prove() {
  // The open or not, statx, the open anew, the switch, the change, and the
  // sizing and the read of what is read back.
  constexpr int kMostCalls = 7;
  constexpr By kBy = BY;
  for (Kind kind : {Kind::kRegular, Kind::kDirectory, Kind::kSpecial}) {
    for (bool acl : {false, true}) {
      ProveChange({.kind = kind, .by = kBy, .acl = acl});
      ProveChange({.kind = kind, .by = kBy, .acl = acl, .gone = true});
      ProveChange({.kind = kind, .by = kBy, .acl = acl, .length = 0});
      for (int failing = 0; failing < kMostCalls; ++failing) {
        ProveChange({.kind = kind, .by = kBy, .acl = acl, .failing = failing});
      }
    }
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
