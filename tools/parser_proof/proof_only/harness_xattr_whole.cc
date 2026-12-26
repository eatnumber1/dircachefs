// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The read of all of an object's xattrs, which the cache records
// (dcfs/backing.cc: ReadXattrs, as it is, with OwnXattrsOf, SplitXattrList and
// the sizings), for crux-llvm, over the stubs of the calls (xattr_stubs.cc).
//
// Proved, for up to two xattrs whose names have 24 or 25 bytes and whose values
// none or 24, the first and the last of them any (kLong says why no fewer), on
// a filesystem with derived xattrs or without, for a failure of any one call
// with any errno, and for a list or a value that shrank or grew between its
// sizing and its read:
// - an answer has every name that is listed, in order, each with its own value,
//   and nothing else: but for the derived ones, and one that is gone (ENODATA)
//   when its value is read;
// - an error is the failed call's own, or ERANGE of what grew; a filesystem
//   without xattrs has none.
// The names of an answer are thus the kernel's list, split; that a client gets
// them joined again is harness_xattr_list.cc.
//
// Not covered: the ACL that dcfs makes on NFS (nfs4_acls: AclOf); more names,
// longer ones, and names that differ in length by more; a value that shrank to
// 22 bytes or fewer (harness_xattr_sized.cc reads short ones); two calls that
// fail; a list or value that is sized as empty and is not when it is read
// (nothing reads it: it is recorded as empty, as it was at the sizing).

#include <array>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

// Lengths of names and values. libc++ keeps a string of up to 22 bytes inside
// the object and leaves the rest of it unwritten, which crux refuses to copy;
// of a longer one, less the one byte that a sizing may take, every byte is
// written.
constexpr size_t kLong = 24;
constexpr size_t kLonger = 25;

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

// `length` bytes, of which the first and the last are any.
ShortBytes WithAnyEnds(size_t length, const ShortBytes &ends) {
  ShortBytes some;
  some.length = length;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) some.bytes[i] = 'n';
  if (length == 0) return some;
  some.bytes[0] = ends.bytes[0];
  some.bytes[length - 1] = ends.bytes[1];
  return some;
}

void AnObject(const Object &object, const Trouble &trouble) {
  g_xattr = {};
  for (const Shape &shape : {object.first, object.second}) {
    if (shape.name == 0) continue;
    StoredXattr &xattr = g_xattr.xattrs[g_xattr.count++];
    xattr.name = WithAnyEnds(shape.name, AnyName(2));
    xattr.value = WithAnyEnds(shape.value, AnyValue(2));
    Assume((xattr.name.bytes[0] == kDerived[0]) == shape.derived);
  }
  // A list has a name once.
  if (g_xattr.count == 2) {
    const auto &[one, other] = g_xattr.xattrs;
    Assume(one.name.view() != other.name.view());
  }
  g_xattr.failing = trouble.failing;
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

void ProveRead(const Object &object, const Trouble &trouble) {
  AnObject(object, trouble);
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  ProtocolEvents events;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  // The first call was made: its time is not asked for again.
  ctx.value.first_backing_call = "first";
  if (object.has_derived) ctx.value.filesystem.derived_xattrs = kDerived;
  FileDescriptor fd;
  g_xattr.fd = -1;

  absl::StatusOr<Xattrs> read = ReadXattrs(ctx.value, fd);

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
