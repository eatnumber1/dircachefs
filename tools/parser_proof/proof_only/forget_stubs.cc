// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a file's last FORGET (harness_forget.cc) needs beside
// open_stubs.cc: the reads of the file's row and what is recorded of it. Each
// stub is the contract of the function it is linked over: any answer that it
// may give, failures included.
#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

ForgetGhost g_forget;

namespace {

// An error of the database: never NotFound (AnyDatabaseError says why).
absl::Status DatabaseError() { return {absl::StatusCode::kInternal, ""}; }
absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

void CheckStatement(InodeId id) {
  Check(id == g_open.id, "statement-inode");
  Check(g_open.transactions == 1, "statement-outside");
}

}  // namespace

// The kernel's lookups of an inode go down by what a FORGET gives back
// (LifetimeTable::Drop, whose other tables are empty in a DirCacheFS). Which
// effects there are is known in each run (harness_forget.cc's cases): crux
// cannot follow the end of a variant that may be any of them.
template <>
absl::StatusOr<DaemonLifetimes::Effects> DaemonLifetimes::Step(Input input) {
  Forgetting forget = std::get<Forgot>(input).forget;
  Check(forget.id == g_open.id, "forget-inode");
  Effects effects;
  auto counted = lookups_.find(forget.id);
  uint64_t count = counted == lookups_.end() ? 0 : counted->second;
  if (count > forget.n) {
    counted->second = count - forget.n;
    return effects;
  }
  if (count < forget.n || count == 0) {
    effects.emplace_back(
        LogUndercount{.id = forget.id, .n = forget.n, .counted = count});
  }
  if (count != 0) lookups_.erase(counted);
  effects.emplace_back(LastLookupGone{.id = forget.id});
  return effects;
}

void AdvanceGuard(Context &, InodeId id) {
  Check(id == g_open.id, "guard-inode");
  g_forget.guard_advanced = true;
}
// The snapshot refuses what is read before a mutation's end, and before this
// guard's advance.
CacheFill BeginFill(const Context &) {
  Check(g_forget.guard_advanced, "snapshot-before-the-guard");
  g_forget.has_snapshot = true;
  constexpr uint64_t kSnapshot = 9;
  return {.seq = kSnapshot};
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
struct RawRow {
  uintptr_t status;
  CachedAttr value;
};
RawRow RowRead(Context &,
               InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawRow RowRead(Context &, InodeId id) {
  Check(id == g_open.id, "row-inode");
  RawRow raw = {.status = Inlined(0), .value = {}};
  absl::Status status = absl::OkStatus();
  // (One that fails does not say whether there is a row.)
  if (OpenFails("get-attr")) {
    status = DatabaseError();
  } else if (!g_open.exists) {
    status = NoRow();
  }
  if (!status.ok()) raw.status = Inlined(status);
  raw.value.st.st_nlink = g_open.links;
  Check(g_forget.row_reads < ForgetGhost::kMostReads, "row-reads");
  bool unread = !status.ok() && !absl::IsNotFound(status);
  g_forget.rows_unread[g_forget.row_reads++] = unread ? raw.status : 0;
  return raw;
}
// Its warning.
void BadTimes(void *absl_nonnull, InodeId, const ReplyAttr &) __asm__(
    "_ZN4dcfs10DirCacheFS11LogBadTimesElRKNS_9ReplyAttrE");
void BadTimes(void *absl_nonnull, InodeId id, const ReplyAttr &reply) {
  ++g_forget.bad_times_told;
  Check(id == g_open.id, "bad-times-of-another");
  Check(!g_forget.times_are_times, "bad-times-of-good-ones");
  // The real one logs nothing without them (harness_log_limits.cc).
  Check(reply.raw_times.has_value(), "bad-times-without-the-times");
}
// NOLINTEND(misc-use-internal-linkage)

std::optional<StatxTimeSet> StatxTimes(const struct statx &) {
  g_forget.times_are_times = Either("times-are-times");
  if (!g_forget.times_are_times) {
    ++g_forget.bad_times;
    return std::nullopt;
  }
  return StatxTimeSet{};
}
ReplyAttr WithStatx(CachedAttr attr, const struct statx &) {
  ReplyAttr reply = {.attr = attr};
  if (!g_forget.times_are_times) reply.raw_times.emplace();
  return reply;
}

absl::StatusOr<std::optional<std::string>> GetXattr(Context &, InodeId id,
                                                    std::string_view) {
  Check(id == g_open.id, "xattr-inode");
  if (Either("no-capability")) {
    g_forget.no_capability = true;
    return NoRow();
  }
  if (OpenFails("get-xattr")) return DatabaseError();
  return std::nullopt;
}

absl::Status MarkUnseenStore(Context &, InodeId id) {
  CheckStatement(id);
  Check(g_forget.guard_advanced, "recorded-before-the-guard");
  if (OpenFails("mark-store")) return DatabaseError();
  g_open.recorded.store = true;
  g_open.store_row = !g_open.mutation_row;
  return absl::OkStatus();
}
absl::Status FillAttrsFromStatx(Context &, InodeId id, CacheFill snapshot,
                                const struct statx &stx) {
  CheckStatement(id);
  Check(g_forget.has_snapshot && snapshot.seq != 0, "recorded-by-no-snapshot");
  Check(g_forget.times_are_times, "recorded-times-that-are-none");
  Check(stx.stx_size == g_open.stx.stx_size &&
            stx.stx_nlink == g_open.stx.stx_nlink && stx.stx_nlink != 0,
        "recorded-what-was-not-read");
  if (OpenFails("fill")) return DatabaseError();
  g_open.recorded.attrs = true;
  MayRecordAttrs();
  return absl::OkStatus();
}
absl::Status EndWrittenHold(Context &, InodeId id) {
  CheckStatement(id);
  if (OpenFails("end-written-hold")) return DatabaseError();
  EndTheHold();
  return absl::OkStatus();
}

// The row goes, and with it its hold's (ON DELETE CASCADE).
absl::Status DeleteInode(Context &, InodeId id) {
  Check(id == g_open.id, "delete-inode");
  Check(g_forget.has_snapshot && g_open.stx.stx_nlink == 0,
        "deleted-without-a-look");
  if (OpenFails("delete")) {
    absl::Status failed = DatabaseError();
    g_forget.undeleted = Inlined(failed);
    return failed;
  }
  g_forget.deleted = true;
  DropRows();
  Committed(false);
  return absl::OkStatus();
}

// The row of a removed object that a link gave a name, through the record's
// descriptor.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
absl::Status
NamedRecorded(Context &, Request &, const void *absl_nonnull mark, InodeId id, uint32_t, const int &fd, ReinstatedHold hold) __asm__(
    "_ZN4dcfs18RecordNamedRemovedERNS_7ContextERNS_7RequestERKNS_10"
    "AnswerMarkEljRKN7bedrock14FileDescriptorENS_14ReinstatedHoldE");
absl::Status NamedRecorded(Context &, Request &,
                           const void *absl_nonnull /*mark*/, InodeId id,
                           uint32_t, const int &fd, ReinstatedHold hold) {
  Check(id == g_open.id, "named-inode");
  Check(!g_open.exists, "a-second-row");
  CheckIsOpen(fd);
  Check(hold == ReinstatedHold::kNone, "hold-of-a-forgotten-file");
  if (OpenFails("record-named")) {
    absl::Status failed = AnyErrno();
    g_forget.unnamed = Inlined(failed);
    return failed;
  }
  RowComesBack(/*held=*/false);
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose member this is.
void FuseRequest::ReplyNone() { ++g_open.replies; }
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
