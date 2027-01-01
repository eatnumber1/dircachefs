// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The read of all of an object's xattrs, which the cache records
// (dcfs/backing.cc: ReadXattrs, as it is, with OwnXattrsOf, SplitXattrList and
// the sizings), for crux-llvm, over the stubs of the calls (xattr_stubs.cc). A
// run is for the one with blocking calls or, by WAITING, for the coroutine,
// over the stub of its open too (xattr_change_stubs.cc).
//
// Proved, for up to two xattrs whose names have 24 or 25 bytes and whose values
// none or 24, the first and the last of them any (kLong says why no fewer), on
// a filesystem with derived xattrs or without, for a failure of any one call
// with any errno, and for a list or a value that shrank or grew by one byte
// between its sizing and its read:
// - an answer has every name that is listed, in order, each with its own value,
//   and nothing else: but for the derived ones, and one that is gone (ENODATA)
//   when its value is read;
// - an error is the failed call's own, or ERANGE of what grew; a filesystem
//   without xattrs has none.
// The names of an answer are thus the kernel's list, split; that a client gets
// them joined again is harness_xattr_list.cc.
//
// Not covered: the ACL that dcfs makes on NFS (nfs4_acls: AclOf); more names,
// longer ones, and names that differ in length by more; a derived prefix of
// more than the one byte here (the real one has twelve); a value that shrank to
// 22 bytes or fewer (harness_xattr_sized.cc reads short ones); two calls that
// fail; a list or value that is sized as empty and is not when it is read
// (nothing reads it: it is recorded as empty, as it was at the sizing).

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/inline_io.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

// Whether the run is for the coroutine.
#ifdef WAITING
constexpr bool kWaiting = true;
#else
constexpr bool kWaiting = false;
#endif

// The prefix of a derived name, on a filesystem that has them.
constexpr std::string_view kDerived = "s";

// The errnos that decide something, and any other.
enum class Errno { kNoData, kNotSupported, kRange, kOther };
constexpr std::array kErrnos = {Errno::kNoData, Errno::kNotSupported,
                                Errno::kRange, Errno::kOther};

int AnErrnoOf(Errno kind) {
  if (kind == Errno::kNoData) return ENODATA;
  if (kind == Errno::kNotSupported) return ENOTSUP;
  if (kind == Errno::kRange) return ERANGE;
  int other = AnyError();
  Assume(other != ENODATA && other != ENOTSUP && other != ERANGE);
  return other;
}

// One xattr of the object: the lengths of its name and value (no name: there is
// none), and whether it is a derived one.
struct Shape {
  size_t name = 0;
  size_t value = 0;
  bool derived = false;
};
struct Trouble {
  int failing = -1;
  Errno error = Errno::kOther;
  Sizing list = Sizing::kExact;
  Sizing value = Sizing::kExact;
  size_t raced = 0;
};
struct Object {
  Shape first = {};
  Shape second = {};
  bool has_derived = false;
};

void AnObject(const Object &object, const Trouble &trouble) {
  g_xattr = {};
  for (const Shape &shape : {object.first, object.second}) {
    if (shape.name == 0) continue;
    StoredXattr &xattr = g_xattr.xattrs[g_xattr.count++];
    xattr.name = AnyLongName(shape.name);
    xattr.value = AnyLongValue(shape.value);
    Assume((xattr.name.bytes[0] == kDerived[0]) == shape.derived);
  }
  // A list has a name once.
  if (g_xattr.count == 2) {
    const auto &[one, other] = g_xattr.xattrs;
    Assume(one.name.view() != other.name.view());
  }
  // (The coroutine's first call is its open.)
  g_xattr.failing = trouble.failing;
  if (kWaiting && trouble.failing >= 0) ++g_xattr.failing;
  g_xattr.error = AnErrnoOf(trouble.error);
  g_xattr.list_sizing = trouble.list;
  g_xattr.value_sizing = trouble.value;
  g_xattr.raced = trouble.raced;
}

using Xattrs = std::vector<std::pair<std::string, std::string>>;

void CheckAnswer(const Object &object, const Xattrs &answer) {
  if (g_xattr.failed == FailedCall::kList && g_xattr.error == ENOTSUP) {
    Check(answer.empty(), "none-supported");
    return;
  }
  Check(g_xattr.failed != FailedCall::kList || g_xattr.error == ERANGE,
        "answer-though-unlisted");
  size_t at = 0;
  for (size_t i = 0; i < g_xattr.count; ++i) {
    const StoredXattr &xattr = g_xattr.xattrs[i];
    if (object.has_derived && xattr.name.bytes[0] == kDerived[0]) continue;
    if (g_xattr.failed == FailedCall::kValue && g_xattr.failed_xattr == i) {
      Check(g_xattr.error == ENODATA, "answer-though-unread");
      continue;
    }
    Check(at < answer.size(), "name-left-out");
    if (at >= answer.size()) return;
    Check(answer[at].first == xattr.name.view(), "name");
    Check(answer[at].second == xattr.value.view(), "value");
    ++at;
  }
  Check(at == answer.size(), "name-made-up");
}

absl::StatusOr<Xattrs> ReadThem(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  if constexpr (kWaiting) {
    g_xattr_change = {};
    InlineIo io;
    co::Request<absl::StatusOr<Xattrs>> request(
        io, ReadXattrs(ctx, state, kXattrInode));
    return AnswerAtOnce(io, request);
  } else {
    FileDescriptor fd;
    g_xattr.fd = -1;
    return ReadXattrs(ctx, state, fd);
  }
}

void ProveRead(const Object &object, const Trouble &trouble) {
  AnObject(object, trouble);
  XattrContext ctx;
  if (object.has_derived) ctx.get().filesystem.derived_xattrs = kDerived;

  absl::StatusOr<Xattrs> read = ReadThem(ctx.get());

  if (read.ok()) {
    CheckAnswer(object, *read);
#ifdef VACUITY_ACCEPT
    if (!read->empty()) Check(false, "vacuity-accept");
#endif
    return;
  }
  int error = CarriedErrno(read.status());
  bool grew = g_xattr.grew && error == ERANGE;
  bool failed = g_xattr.failed != FailedCall::kNone && error == g_xattr.error;
  Check(grew || failed, "error-of-no-call");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

void ProveReadsOf(const Object &object) {
  size_t names =
      (object.first.name != 0 ? 1 : 0) + (object.second.name != 0 ? 1 : 0);
  ProveRead(object, {});
  ProveRead(object, {.list = Sizing::kOneLess});
  ProveRead(object, {.list = Sizing::kOneMore});
  for (size_t i = 0; i < names; ++i) {
    ProveRead(object, {.value = Sizing::kOneLess, .raced = i});
    // (An empty one that was longer: see kLong.)
    size_t length = i == 0 ? object.first.value : object.second.value;
    if (length == 0) continue;
    ProveRead(object, {.value = Sizing::kOneMore, .raced = i});
  }
  // The list's two calls, and two of each value.
  int calls = 2 + (2 * static_cast<int>(names));
  for (int failing = 0; failing < calls; ++failing) {
    for (Errno error : kErrnos) {
      ProveRead(object, {.failing = failing, .error = error});
    }
  }
}

// The run takes one of these (OBJECT): together they are too long for one.
constexpr std::array kObjects = {
    Object{},
    Object{.first = {.name = kLong, .value = kLong}},
    Object{.first = {.name = kLong, .value = kLong},
           .second = {.name = kLonger}},
    Object{.first = {.name = kLonger},
           .second = {.name = kLonger, .value = kLong}},
    Object{.first = {.name = kLong, .value = kLong, .derived = true},
           .second = {.name = kLonger, .value = kLong},
           .has_derived = true},
    Object{.first = {.name = kLong, .value = kLong},
           .second = {.name = kLonger, .value = kLong, .derived = true},
           .has_derived = true},
    Object{.first = {.name = kLong, .value = kLong, .derived = true},
           .second = {.name = kLonger, .value = kLong, .derived = true},
           .has_derived = true},
    Object{.first = {.name = kLong, .value = kLong},
           .second = {.name = kLonger, .value = kLong},
           .has_derived = true},
};

void Prove() { ProveReadsOf(kObjects[OBJECT]); }

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
