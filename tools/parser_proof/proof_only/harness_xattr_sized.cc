// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one read of an xattr or of the list of names that a client's own request
// is (dcfs/backing.cc: ReadXattrFdSized and ListXattrsFdSized, as they are,
// with CoGetXattr and ListXattrOPath), for crux-llvm, over the stubs of the
// calls (xattr_stubs.cc).
//
// Proved, for a value of up to three bytes, a list of up to two names of up to
// two bytes each, any bytes in them, any room that the client offers of up to
// four bytes for a value and seven for a list, and any errno of the call or of
// the switch to the caller:
// - the answer is that of getxattr(2) or listxattr(2) with the same room: the
//   length alone for size 0, ERANGE for one that does not fit, else the length
//   and exactly the bytes;
// - no such xattr, or a filesystem without them, is an absent one, and an empty
//   list; every other errno is the answer;
// - one call is made, on the object of the descriptor, and a list's as the
//   caller, its groups included, with the daemon's capabilities.
//
// Not covered: a write past the room that stays inside the buffer's own 256
// bytes (absl::FixedArray's, on the stack), as crux knows allocations; longer
// values and lists (nothing decides by a length but whether it fits); that each
// stub is what its call does.

#include <array>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/inline_io.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

constexpr size_t kMostRoom = 7;

// Whether an answer of `length` bytes, which are `all`, is a call's with `size`
// bytes of room.
void CheckSized(const XattrBytes &read, size_t size, std::string_view all) {
  Check(read.length == all.size(), "length");
  Check(size == 0 || all.size() <= size, "too-long-for-the-room");
  Check(read.bytes == (size == 0 ? "" : all), "bytes");
}

void ProveValue(size_t length, size_t size, bool fails) {
  AssertMayWaitForDisk();
  g_xattr = {};
  g_xattr.count = 1;
  g_xattr.xattrs[0] = {.name = AnyName(1), .value = AnyValue(length)};
  if (fails) g_xattr.failing = 0;
  g_xattr.error = AnyError();

  FileDescriptor fd;
  g_xattr.fd = -1;
  const StoredXattr &xattr = g_xattr.xattrs[0];
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<XattrBytes>>> request(
      io, ReadXattrFdSized(fd, xattr.name.view(), size));
  absl::StatusOr<std::optional<XattrBytes>> read = AnswerAtOnce(io, request);

  Check(g_xattr.calls == 1, "one-call");
  if (fails) {
    bool absent = g_xattr.error == ENODATA || g_xattr.error == ENOTSUP;
    Check(read.ok() == absent, "absent");
    if (read.ok()) {
      Check(!read->has_value(), "absent");
    } else {
      Check(CarriedErrno(read.status()) == g_xattr.error, "errno");
    }
    return;
  }
  bool fits = size == 0 || length <= size;
  Check(read.ok() == fits, "fits");
  if (read.ok()) {
    Check(read->has_value(), "present");
    if (!read->has_value()) return;
    CheckSized(**read, size, xattr.value.view());
#ifdef VACUITY_ACCEPT
    if (size != 0 && length != 0) Check(false, "vacuity-accept");
#endif
  } else {
    Check(CarriedErrno(read.status()) == ERANGE, "erange");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
  }
}

// `failing`: 0 the switch, 1 the call, -1 neither.
void CheckNoList(const absl::StatusOr<XattrBytes> &read, int failing) {
  bool none = failing == 1 && g_xattr.error == ENOTSUP;
  Check(read.ok() == none, "no-xattrs");
  if (read.ok()) {
    Check(read->length == 0 && read->bytes.empty(), "no-xattrs");
  } else {
    Check(CarriedErrno(read.status()) == g_xattr.error, "errno");
  }
}

void CheckList(const absl::StatusOr<XattrBytes> &read, size_t size) {
  size_t length = 0;
  std::array<char, 2 * (kMostXattrBytes + 1)> list = {};
  for (size_t i = 0; i < g_xattr.count; ++i) {
    for (char byte : g_xattr.xattrs[i].name.view()) list[length++] = byte;
    ++length;
  }
  bool fits = size == 0 || length <= size;
  Check(read.ok() == fits, "fits");
  if (read.ok()) {
    CheckSized(*read, size, {list.data(), length});
  } else {
    Check(CarriedErrno(read.status()) == ERANGE, "erange");
  }
}

void ProveList(size_t first, size_t second, size_t size, int failing) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_xattr = {};
  g_xattr.count = (first != 0 ? 1 : 0) + (second != 0 ? 1 : 0);
  g_xattr.xattrs[0].name = AnyName(first);
  g_xattr.xattrs[1].name = AnyName(second);
  g_xattr.failing = failing;
  g_xattr.error = AnyError();
  g_xattr.has_caller = true;

  FileDescriptor fd;
  g_xattr.fd = -1;
  XattrContext ctx;
  Credentials caller = XattrCaller();
  InlineIo io;
  co::Request<absl::StatusOr<XattrBytes>> request(
      io, ListXattrsFdSized(ctx.get(), state, caller, fd, size));
  absl::StatusOr<XattrBytes> read = AnswerAtOnce(io, request);

  Check(g_xattr.bodies == (failing == 0 ? 0 : 1), "not-as-the-caller");
  Check(g_xattr.calls == (failing == 0 ? 1 : 2), "one-call");
  Check(g_xattr.required.ToKernel() == 0 &&
            g_xattr.root == RootCapabilities::kTheDaemons,
        "capabilities");
  if (failing >= 0) {
    CheckNoList(read, failing);
  } else {
    CheckList(read, size);
  }
}

void Prove() {
  for (size_t size = 0; size <= kMostXattrBytes + 1; ++size) {
    for (size_t length = 0; length <= kMostXattrBytes; ++length) {
      ProveValue(length, size, /*fails=*/false);
    }
    ProveValue(1, size, /*fails=*/true);
  }
  for (size_t size = 0; size <= kMostRoom; ++size) {
    ProveList(0, 0, size, -1);
    for (size_t first = 1; first <= 2; ++first) {
      for (size_t second = 0; second <= 2; ++second) {
        ProveList(first, second, size, -1);
      }
    }
    ProveList(1, 0, size, 0);
    ProveList(1, 0, size, 1);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
