// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reads of an object's whole set of xattrs that the cache does not know
// (dcfs/backing.cc: RefreshXattrs and ReadReleasedXattrs, and ListXattrsSized
// for a client, as they are), for crux-llvm, over the stubs of the calls
// (xattr_stubs.cc) and of the cache's records (xattr_record_stubs.cc). That the
// set read is the whole one is harness_xattr_whole.cc.
//
// Proved, for an object with one xattr or none, for a failure of any one call
// with any errno, and for another request that adds the xattr, removes it or
// changes its value to any other, longer or shorter, before any one of the
// calls or between the last and the record:
// - what is recorded is the set that the object has then, never the one before
//   the other request; without one it is recorded;
// - the list is asked for its length once and read once, with that length, and
//   so is the value; also where it grew between the two;
// - an error is the failed call's own, or ERANGE of what grew, with nothing
//   recorded;
// - the read at a last release is not made while a dead mount may write the
//   file, once the set is recorded whole, or where the cache cannot say; else
//   it is a set that the object had meanwhile, or nothing if it failed;
// - a client's own list is read once, as the caller, with the caller's room;
// - but for the read at a last release, the calls of the daemon's own are
//   waited for, and the request has its own state after each.
//
// Not covered: what a fill's guard is (metadata_cache.cc; the stub refuses one
// that another request changed since its snapshot); a change between the
// snapshot and the first call (the stub of BeginFill makes it before the
// snapshot; the fill would be refused); two requests that change the set
// meanwhile; what is logged where the cache cannot say (WarnUncached is a
// stub); more xattrs; the ACL that dcfs makes on NFS (nfs4_acls);
// names and values of other lengths (kLong).

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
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
enum class Read { kRefresh, kReleased, kList };
constexpr Read kRead = READ;

constexpr uint64_t kUnique = 7;  // chosen: any

// No length, where there is no xattr.
constexpr size_t kNone = ~size_t{0};

struct Case {
  size_t length = kLong;
  int changes_at = -1;
  size_t then = kNone;
  int failing = -1;
  size_t size = 0;
  Recording fill = Recording::kMade;
  bool dead = false;
  bool whole = false;
  bool whole_fails = false;
};

StoredXattr With(const ShortBytes &name, size_t length) {
  return {.name = name,
          .value = AnyLongValue(length == kNone ? 0 : length),
          .gone = length == kNone ? 1U : 0U};
}

void AnObject(const Case &c) {
  g_xattr = {};
  g_xattr.count = 1;
  ShortBytes name = AnyLongName(kLong);
  g_xattr.xattrs[0] = With(name, c.length);
  g_xattr.changes_at = c.changes_at;
  g_xattr.then = With(name, c.then);
  g_xattr.failing = c.failing;
  g_xattr.error = AnyError();
  g_xattr.has_caller = kRead == Read::kList;
  g_xattr_change = {};
  g_xattr_record = {};
  g_xattr_record.fill = c.fill;
  g_xattr_record.whole = c.whole;
  g_xattr_record.whole_fails = c.whole_fails;
}

// Whether a call failed with what says that there is none, whatever the ghost's
// object has.
bool SaidNone() {
  if (g_xattr.failed == FailedCall::kList) return g_xattr.error == ENOTSUP;
  return g_xattr.failed == FailedCall::kValue && g_xattr.error == ENODATA;
}

void CheckError(const Case &c, const absl::Status &status) {
  int error = CarriedErrno(status);
  Check((g_xattr.grew && error == ERANGE) ||
            (c.failing >= 0 && g_xattr.calls > c.failing &&
             error == g_xattr.error),
        "error-of-no-call");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

void CheckClosed() {
  Check(!g_xattr_change.opened[kPathFd] || g_xattr_change.closed[kPathFd],
        "left-open");
}

void CheckAsked(const AskedSizes &asked) {
  Check(asked.count <= 2, "asked-twice");
  Check(asked.count == 0 || asked.sizes[0] == 0, "read-unsized");
  Check(asked.count <= 1 || asked.sizes[1] == asked.told[0],
        "read-with-another-size");
}

// From here another request may have the state of `ctx` during each call that
// is waited for.
void ServeAnother(Context &ctx) {
  ctx.request.unique = kUnique;
  g_xattr.request = &ctx.request;
}

// The end of that, where the request has its own state.
void CheckOwnState(const Context &ctx) {
  g_xattr.request = nullptr;
  Check(ctx.request.unique == kUnique && ctx.request.backing_calls <= 2,
        "state-of-another");
}

void ProveRefresh(const Case &c) {
  AnObject(c);
  XattrContext ctx;

  ServeAnother(ctx.get());
  absl::Status status =
      RefreshXattrs(ctx.get(), ctx.get().request, kXattrInode);
  CheckOwnState(ctx.get());

  CheckAsked(g_xattr.lists);
  CheckAsked(g_xattr.values);
  CheckClosed();
  const XattrRecord &record = g_xattr_record;
  if (record.made) {
    const StoredXattr &now = g_xattr.xattrs[0];
    const StoredXattr &made = record.recorded[0];
    bool none = now.gone != 0 || SaidNone();
    Check(record.count == (none ? 0U : 1U), "recorded-old");
    if (!none && record.count == 1) {
      Check(made.name.view() == now.name.view(), "recorded-another");
      Check(made.value.view() == now.value.view(), "recorded-old");
    }
  }
  if (!status.ok()) {
    Check(!record.made, "recorded-an-error");
    if (c.fill != Recording::kFailed || record.asked == 0) {
      CheckError(c, status);
    }
    return;
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  Check(record.asked == 1, "recorded-once");
  if (!g_xattr.changed && c.fill == Recording::kMade) {
    Check(record.made, "unrecorded");
  }
}

using Xattrs = std::vector<std::pair<std::string, std::string>>;

bool IsTheSet(const Xattrs &set, const StoredXattr &stored) {
  if (stored.gone != 0) return set.empty();
  return set.size() == 1 && set[0].first == stored.name.view() &&
         set[0].second == stored.value.view();
}

void ProveReleased(const Case &c) {
  AnObject(c);
  StoredXattr first = g_xattr.xattrs[0];
  XattrContext ctx;
  if (c.dead) ctx.get().dead_held.insert(kXattrInode);
  FileDescriptor fd;
  g_xattr.fd = -1;

  std::optional<Xattrs> set =
      ReadReleasedXattrs(ctx.get(), ctx.get().request, kXattrInode, fd);

  CheckAsked(g_xattr.lists);
  CheckAsked(g_xattr.values);
  Check(g_xattr_record.asked == 0, "recorded");
  if (c.dead || c.whole || c.whole_fails) {
    Check(!set.has_value() && g_xattr.calls == 0, "read-for-nothing");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  bool failed = c.failing >= 0 && g_xattr.calls > c.failing && !SaidNone();
  if (!set.has_value()) {
    Check(failed || g_xattr.grew, "unread");
    return;
  }
  Check(!failed, "set-though-unread");
  Check((SaidNone() && set->empty()) || IsTheSet(*set, first) ||
            IsTheSet(*set, g_xattr.xattrs[0]),
        "set");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

void ProveList(const Case &c) {
  AnObject(c);
  XattrContext ctx;

  Credentials caller = XattrCaller();
  InlineIo io;
  co::Request<absl::StatusOr<XattrBytes>> request(
      io, ListXattrsSized(ctx.get(), ctx.get().request, caller, kXattrInode,
                          c.size));
  ServeAnother(ctx.get());
  absl::StatusOr<XattrBytes> list = AnswerAtOnce(io, request);
  CheckOwnState(ctx.get());

  CheckClosed();
  Check(g_xattr_record.asked == 0, "recorded");
  if (!list.ok()) {
    CheckError(c, list.status());
    return;
  }
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  // The open, the switch and the one call.
  constexpr int kCalls = 3;
  Check(g_xattr.calls == kCalls, "one-call");
  Check(g_xattr.lists.count == 1 && g_xattr.lists.sizes[0] == c.size,
        "not-the-clients-room");
  const StoredXattr &now = g_xattr.xattrs[0];
  if (now.gone != 0 || SaidNone()) {
    Check(list->length == 0 && list->bytes.empty(), "list");
    return;
  }
  Check(list->length == now.name.length + 1, "list");
  Check(c.size == 0 || c.size >= list->length, "too-long-for-the-room");
  Check(c.size == 0 ? list->bytes.empty()
                    : list->bytes ==
                          std::string_view(now.name.bytes.data(), list->length),
        "list");
}

void ProveRead(const Case &c) {
  if (kRead == Read::kRefresh) ProveRefresh(c);
  if (kRead == Read::kReleased) ProveReleased(c);
  if (kRead == Read::kList) ProveList(c);
}

// What the value is, or becomes.
constexpr std::array kLengths = {kNone, kLong, kLonger};

void Prove() {
  // The open or the switch, and the sizing and the read of the list and of the
  // value.
  constexpr int kMostCalls = 5;
  for (size_t length : kLengths) {
    ProveRead({.length = length});
    for (int at = 0; at <= kMostCalls; ++at) {
      ProveRead({.length = length, .failing = at});
      for (size_t then : kLengths) {
        ProveRead({.length = length, .changes_at = at, .then = then});
      }
    }
  }
  ProveRead({.fill = Recording::kRefused});
  ProveRead({.fill = Recording::kFailed});
  ProveRead({.dead = true});
  ProveRead({.whole = true});
  ProveRead({.whole_fails = true});
  // A list that does not fit, and one that does.
  ProveRead({.size = kLong});
  ProveRead({.size = kLong + 1});
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
