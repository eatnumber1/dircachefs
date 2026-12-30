// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reads of one xattr that the cache does not know (dcfs/backing.cc:
// RefreshXattr, ResolveXattrForClient, ReadPhase3Xattr and ReadDerivedXattr, as
// they are, with ReadXattrSized, XattrOf and XattrFdOf), for crux-llvm, over
// the stubs of the calls (xattr_stubs.cc) and of the cache's records
// (xattr_record_stubs.cc).
//
// Proved, for an xattr that is there or not, with an open descriptor of the
// object or without, for a failure of any one call with any errno, and for
// another request that sets it, removes it or changes its value to any other,
// longer or shorter, before any one of the calls or between the last and the
// record; and for a value that grew before its read, with a failure of any one
// call that a client's own read then makes:
// - what is recorded is what the object has then, never what it had before the
//   other request; without one it is recorded;
// - the answer is a value that the object had meanwhile, whole, or that it has
//   none, also where the record fails; a client's own read answers as
//   getxattr(2) with its room does;
// - an error is the failed call's own, or ERANGE of a value that grew, with
//   nothing recorded;
// - a value is asked for its length once and read once, with that length; and
//   for a client whose value grew between the two once more, with the client's
//   own room (the count leaves out a call that itself fails with ERANGE);
// - a derived xattr is read as the caller, in one call with the caller's room,
//   and is recorded nowhere, and neither is phase 3's read;
// - of a read by a coroutine, which is each but phase 3's, the calls of the
//   daemon's own are waited for, and the request has its own state after each.
//
// Not covered: what a fill's guard is (metadata_cache.cc; the stub refuses one
// that another request changed since its snapshot); a change between the
// snapshot and the first call (the stub of BeginFill makes it before the
// snapshot; the fill would be refused); two requests that change the value
// meanwhile; what is logged of a failed record, and of which (AnswerUnrecorded
// is a stub; the real one says nothing of a NotFound); that RefreshXattr is
// asked for no derived xattr, which is its callers' part, as it does not look;
// the ACL that dcfs makes on NFS (nfs4_acls); values of other lengths (kLong).

#include <array>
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
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/inline_io.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_record_ghost.h"

namespace dcfs {
namespace {

// The run takes one of these (READ).
enum class Read { kRefresh, kForClient, kPhase3, kDerived };
constexpr Read kRead = READ;

// No length, where there is no value.
constexpr size_t kNone = ~size_t{0};

// The value at first and, if another request changes it, from which call on and
// into what (kNone: none).
struct Case {
  bool open = false;
  size_t length = kLong;
  int changes_at = -1;
  size_t then = kNone;
  int failing = -1;
  size_t size = 0;
  Recording fill = Recording::kMade;
};

StoredXattr With(const ShortBytes &name, size_t length) {
  return {.name = name,
          .value = AnyLongValue(length == kNone ? 0 : length),
          .gone = length == kNone ? 1U : 0U};
}

void AnObject(const Case &c) {
  g_xattr = {};
  g_xattr.count = 1;
  ShortBytes name = AnyName(2);
  g_xattr.xattrs[0] = With(name, c.length);
  g_xattr.changes_at = c.changes_at;
  g_xattr.then = With(name, c.then);
  g_xattr.failing = c.failing;
  g_xattr.error = AnyError();
  g_xattr.has_caller = kRead == Read::kDerived;
  g_xattr_change = {};
  g_xattr_record = {};
  g_xattr_record.fill = c.fill;
  if (c.open) g_xattr.fd = static_cast<int>(kOpenFd);
}

// Any of the four, as one type: the length and the bytes, or none.
using Answer = absl::StatusOr<std::optional<XattrBytes>>;

Answer Whole(absl::StatusOr<std::optional<std::string>> read) {
  if (!read.ok()) return read.status();
  if (!read->has_value()) return std::nullopt;
  return XattrBytes{.length = (*read)->size(), .bytes = **std::move(read)};
}

// What `request` answers, whose calls each answer at once here, while the
// request's state is another's.
template <typename T>
absl::StatusOr<T> AnswerOf(Context &ctx, InlineIo &io,
                           co::Request<absl::StatusOr<T>> &request) {
  constexpr uint64_t kUnique = 7;  // chosen: any
  Request &state = ctx.request;
  state.unique = kUnique;
  g_xattr.request = &state;
  absl::StatusOr<T> answer = AnswerAtOnce(io, request);
  g_xattr.request = nullptr;
  // The read, and a client's own after it.
  constexpr uint64_t kMostNoted = 2;
  Check(state.unique == kUnique && state.backing_calls <= kMostNoted,
        "state-of-another");
  return answer;
}

Answer AskOn(Context &ctx, const Case &c,
             absl::optional_ref<const FileDescriptor> open) {
  // (AnObject's name: one that another request changes keeps it.)
  std::string_view name = g_xattr.xattrs[0].name.view();
  InlineIo io;
  switch (kRead) {
    case Read::kRefresh: {
      co::Request<absl::StatusOr<std::optional<std::string>>> request(
          io, RefreshXattr(ctx, ctx.request, kXattrInode, name, open));
      return Whole(AnswerOf(ctx, io, request));
    }
    case Read::kForClient: {
      co::Request<absl::StatusOr<std::optional<XattrBytes>>> request(
          io, ResolveXattrForClient(ctx, ctx.request, kXattrInode, name, c.size,
                                    open));
      return AnswerOf(ctx, io, request);
    }
    case Read::kPhase3:
      return Whole(ReadPhase3Xattr(ctx, ctx.request, kXattrInode, name, open));
    case Read::kDerived: {
      Credentials caller = XattrCaller();
      co::Request<absl::StatusOr<XattrBytes>> request(
          io, ReadDerivedXattr(ctx, ctx.request, caller, kXattrInode, name,
                               c.size, open));
      absl::StatusOr<XattrBytes> read = AnswerOf(ctx, io, request);
      if (!read.ok()) return read.status();
      return *std::move(read);
    }
  }
}

Answer Ask(const Case &c) {
  XattrContext ctx;
  std::optional<FileDescriptor> open;
  if (c.open) open = NumberedFd(kOpenFd);
  Answer answer = AskOn(ctx.get(), c, open);
  Check(!g_xattr_change.closed[kOpenFd], "closed-the-given");
  return answer;
}

bool Is(absl::optional_ref<const XattrBytes> answer, const StoredXattr &stored,
        size_t size) {
  if (!answer.has_value()) return stored.gone != 0;
  if (stored.gone != 0 || answer->length != stored.value.length) return false;
  // The length alone, for a client that asks for no more.
  if (size == 0 && answer->bytes.empty()) {
    return kRead == Read::kForClient || kRead == Read::kDerived;
  }
  return answer->bytes == stored.value.view();
}

// Whether a read failed with what says that there is none, whatever the ghost's
// object has.
bool SaidNone() {
  return g_xattr.failed == FailedCall::kValue &&
         (g_xattr.error == ENODATA || g_xattr.error == ENOTSUP);
}

void CheckRecord(const Case &c) {
  const XattrRecord &record = g_xattr_record;
  Check(record.told == (record.asked != 0 && c.fill == Recording::kFailed),
        "told");
  if (record.made) {
    const StoredXattr &now = g_xattr.xattrs[0];
    const StoredXattr &made = record.recorded[0];
    Check(made.name.view() == now.name.view(), "recorded-another");
    if (SaidNone()) {
      Check(made.gone != 0, "recorded-though-none");
      return;
    }
    Check(made.gone == now.gone, "recorded-old");
    Check(made.gone != 0 || made.value.view() == now.value.view(),
          "recorded-old");
  }
}

void CheckAnswer(const Case &c, absl::optional_ref<const XattrBytes> answer,
                 const StoredXattr &first) {
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  Check((SaidNone() && !answer.has_value()) || Is(answer, first, c.size) ||
            Is(answer, g_xattr.xattrs[0], c.size),
        "answer");
}

void CheckError(const Case &c, const absl::Status &status,
                const StoredXattr &first) {
  const StoredXattr &now = g_xattr.xattrs[0];
  Check(!g_xattr_record.made, "recorded-an-error");
  int error = CarriedErrno(status);
  bool none = kRead == Read::kDerived && error == ENODATA &&
              (first.gone != 0 || now.gone != 0);
  // A client's own is asked again, with its room.
  bool client = kRead == Read::kForClient || kRead == Read::kDerived;
  bool grew = g_xattr.grew && error == ERANGE &&
              (!client || (c.size != 0 && now.value.length > c.size));
  bool failed =
      c.failing >= 0 && g_xattr.calls > c.failing && error == g_xattr.error;
  Check(none || grew || failed, "error-of-no-call");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

// A value is sized once and read once, with that size; what grew meanwhile a
// client's own request asks for once more, with the client's.
void CheckCalls(const Case &c) {
  const AskedSizes &asked = g_xattr.values;
  if (kRead == Read::kDerived) {
    Check(asked.count <= 1, "asked-twice");
    Check(asked.count == 0 || asked.sizes[0] == c.size, "not-the-clients-room");
    return;
  }
  bool again = kRead == Read::kForClient && g_xattr.grew;
  // A call that fails so is taken for a value that grew.
  bool failed = c.failing >= 0 && g_xattr.calls > c.failing;
  if (failed && g_xattr.error == ERANGE) return;
  // The sizing and the read, and the client's own.
  constexpr size_t kSized = 2;
  Check(asked.count <= (again ? kSized + 1 : kSized), "asked-twice");
  Check(asked.count == 0 || asked.sizes[0] == 0, "read-unsized");
  Check(asked.count <= 1 || asked.sizes[1] == asked.told[0],
        "read-with-another-size");
  Check(asked.count <= kSized || asked.sizes[2] == c.size,
        "not-the-clients-room");
}

void ProveRead(const Case &c) {
  AnObject(c);
  StoredXattr first = g_xattr.xattrs[0];

  Answer answer = Ask(c);

  CheckRecord(c);
  CheckCalls(c);
  Check(!g_xattr_change.opened[kPathFd] || g_xattr_change.closed[kPathFd],
        "left-open");
  if (kRead == Read::kDerived && answer.ok()) {
    Check(g_xattr.read_as_caller, "caller");
  }
  bool records = kRead == Read::kRefresh || kRead == Read::kForClient;
  Check(records || g_xattr_record.asked == 0, "recorded");
  if (answer.ok()) {
    CheckAnswer(c, *answer, first);
  } else {
    CheckError(c, answer.status(), first);
  }
  if (answer.ok() && records && c.failing < 0 && !g_xattr.changed &&
      c.fill == Recording::kMade) {
    Check(g_xattr_record.made, "unrecorded");
  }
}

// What the value is, or becomes.
constexpr std::array kLengths = {kNone, kLong, kLonger};

void ProveReads(bool open, size_t size) {
  // The open or the switch, the sizing, the read, and the client's own.
  constexpr int kMostCalls = 5;
  for (size_t length : kLengths) {
    ProveRead({.open = open, .length = length, .size = size});
    for (int at = 0; at < kMostCalls; ++at) {
      ProveRead({.open = open, .length = length, .failing = at, .size = size});
      for (size_t then : kLengths) {
        ProveRead({.open = open,
                   .length = length,
                   .changes_at = at,
                   .then = then,
                   .size = size});
      }
    }
  }
  for (Recording fill : {Recording::kRefused, Recording::kFailed}) {
    ProveRead({.open = open, .size = size, .fill = fill});
  }
  // The value grows between its sizing and its read: only then are there calls
  // after that read.
  int read = open ? 1 : 2;
  for (int at = read + 1; at < kMostCalls; ++at) {
    ProveRead({.open = open,
               .changes_at = read,
               .then = kLonger,
               .failing = at,
               .size = size});
  }
}

void Prove() {
  for (bool open : {false, true}) {
    ProveReads(open, 0);
    if (kRead == Read::kForClient || kRead == Read::kDerived) {
      ProveReads(open, kLong);
    }
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
