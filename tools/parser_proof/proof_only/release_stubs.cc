// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a last release's record
// (harness_release_record.cc): the metadata cache's statements and the reads
// of the file. Each stub is the contract of the function it is linked over: it
// gives any answer that the function may, failures included, changes the ghost
// (release_ghost.h) as the function changes the database, and checks what it is
// asked for. SQLite is not proved here, nor SameAttrs, whose answer is any.
#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/release_ghost.h"

namespace dcfs {

ReleaseGhost g_release;

bool IsTheReleasedStatx(const struct statx &stx) {
  const struct statx &answer = g_release.stx;
  return stx.stx_size == answer.stx_size && stx.stx_nlink == answer.stx_nlink &&
         stx.stx_mode == answer.stx_mode &&
         stx.stx_ctime.tv_sec == answer.stx_ctime.tv_sec;
}

namespace {

using XattrSet = std::vector<std::pair<std::string, std::string>>;

// What every later request, and the next start, may find in the database. Asked
// before it is known whether the commit succeeds: a power cut may leave the
// database either way.
void CheckWhatIsCommitted() {
  const ReleasedRows &rows = g_release.rows;
  // Without a row in `inodes` there is nothing to keep.
  if (!g_release.exists) return;
  if (rows.known && rows.recorded) {
    Check(!g_release.unseen, "known-though-stored-to-unseen");
    Check(g_release.stx.stx_nlink != 0, "known-though-removed");
  }
  // A hold that a dead connection or the kernel's last FORGET is to end.
  if (g_release.dead || g_release.written) {
    Check(rows.held || !g_release.had_hold, "hold-lost");
    Check(rows.dirty, "kept-hold-not-dirty");
  }
  // The access time that the kernel's reads left is not durable, so the row is
  // owed to a sync point, unless nothing has changed since the open.
  bool nothing_changed =
      g_release.copied && g_release.same && rows.known && rows.recorded;
  Check(rows.dirty || nothing_changed, "change-not-dirty");
  // A sync point that began before this must not clear the row. (The guard of
  // a dead connection's file advances when that is gone.)
  Check(nothing_changed || g_release.guard_advanced || g_release.dead,
        "guard-not-advanced");
}

// Before each statement of the record.
void CheckMayRun(InodeId id) {
  Check(id == g_release.id, "statement-inode");
  Check(g_release.transactions > 0, "statement-outside");
  Check(!g_release.ended, "statement-after-the-end");
}

// A statement fails alone, or ends every transaction that it is in.
absl::Status FailedStatement() {
  g_release.database_failed = true;
  if (Either("ends-the-transaction")) g_release.ended = true;
  return AnyDatabaseError();
}

// NotFound, with no text.
absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

// A read of the file may wait for a disk, and a mutation of the inode may come
// in between.
void CheckMayRead(const FileDescriptor *absl_nullable fd) {
  Check(g_release.transactions == 0, "read-in-a-transaction");
  Check(fd == g_release.fd, "read-of-another-file");
  g_release.may_record = false;
  if (g_release.has_snapshot && Either("mutation")) {
    g_release.fill_allowed = false;
  }
}

// `failed`, which is kept in `told`.
absl::Status Told(absl::Status failed, uintptr_t &told) {
  told = Inlined(failed);
  return failed;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// BEGIN or SAVEPOINT, `body`, and COMMIT or RELEASE (cache_stubs.cc says more):
// a body's error, or that of one of the two, leaves the rows as they were.
absl::Status
ReleaseTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status ReleaseTransaction(sqlite3::Connection &,
                                absl::FunctionRef<absl::Status()> body,
                                sqlite3::Durability) {
  Check(!g_release.ended, "statement-after-the-end");
  if (Either("begin")) {
    g_release.database_failed = true;
    return AnyDatabaseError();
  }
  ReleasedRows before = g_release.rows;
  ++g_release.transactions;
  absl::Status status = body();
  --g_release.transactions;
  if (!status.ok()) {
    g_release.rows = before;
    return status;
  }
  // What a body goes on with after its transaction has ended is no part of it.
  Check(!g_release.ended, "commit-after-the-end");
  if (g_release.transactions == 0) CheckWhatIsCommitted();
  if (Either("commit")) {
    g_release.rows = before;
    g_release.database_failed = true;
    return AnyDatabaseError();
  }
  return absl::OkStatus();
}

CacheFill BeginFill(const Context &) {
  Check(!g_release.asked, "snapshot-after-the-statx");
  g_release.snapshot = Any64("snapshot");
  g_release.has_snapshot = true;
  return {.seq = g_release.snapshot};
}

bool CanFill(const Context &, CacheFill snapshot, InodeId id) {
  Check(g_release.has_snapshot && snapshot.seq == g_release.snapshot,
        "fill-snapshot");
  Check(id == g_release.id, "fill-inode");
  g_release.may_record = g_release.fill_allowed;
  return g_release.fill_allowed;
}

bool StatxTimesAreTimes(const struct statx &stx) {
  Check(IsTheReleasedStatx(stx), "times-of-the-statx");
  return g_release.times_are_times;
}

// absl::StatusOr<T> as it lies in memory, with a value beside an error too
// (io_stubs.cc, RawStat).
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx ReleaseStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx ReleaseStatx(DirFd fd, std::string_view, int, unsigned int) {
  CheckMayRead(fd.descriptor());
  Check(!g_release.asked, "a-second-statx");
  Check(!g_release.hold_ends, "read-after-the-hold");
  g_release.asked = true;
  RawStatx raw = {.status = Inlined(0), .value = g_release.stx};
  if (Either("statx")) {
    raw.status = Inlined(AnyErrno());
    g_release.unread = raw.status;
  } else {
    g_release.answered = true;
  }
  return raw;
}

struct RawAttr {
  uintptr_t status;
  CachedAttr value;
};
RawAttr ReleasedRow(Context &,
                    InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr ReleasedRow(Context &, InodeId id) {
  Check(id == g_release.id, "row-inode");
  RawAttr raw = {.status = Inlined(0), .value = {}};
  raw.value.valid = g_release.rows.known;
  if (!g_release.exists) raw.status = Inlined(NoRow());
  if (Either("get-attr")) {
    raw.status = Inlined(AnyDatabaseError());
    g_release.row_unread = true;
    g_release.database_failed = true;
  }
  return raw;
}

struct RawCopy {
  uintptr_t status;
  std::optional<CachedAttr> value;
};
RawCopy ReleasedCopy(Context &,
                     InodeId id) __asm__("_ZN4dcfs8HeldCopyERNS_7ContextEl");
RawCopy ReleasedCopy(Context &, InodeId id) {
  Check(id == g_release.id, "copy-inode");
  RawCopy raw = {.status = Inlined(0), .value = CachedAttr{}};
  raw.value->valid = g_release.copied;
  if (!g_release.rows.held) raw.value.reset();
  if (Either("held-copy")) {
    raw.status = Inlined(AnyDatabaseError());
    g_release.copy_unread = raw.status;
  }
  return raw;
}

// False where a time is no time (dcfs/metadata_cache.h).
bool SameAttrs(const CachedAttr &attr, const struct statx &stx) {
  Check(attr.valid && g_release.copied, "compared-with-no-copy");
  Check(IsTheReleasedStatx(stx), "compare-the-statx");
  return g_release.same && g_release.times_are_times;
}

// A statx whose times are no times marks the row unknown and leaves the rest.
absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayRun(id);
  Check(IsTheReleasedStatx(stx) && g_release.answered, "record-the-statx");
  Check(g_release.may_record, "record-not-allowed");
  if (Either("update")) return FailedStatement();
  if (!g_release.exists) return NoRow();
  g_release.rows.known = g_release.times_are_times;
  if (g_release.times_are_times) g_release.rows.recorded = true;
  return absl::OkStatus();
}

// A static of a function, made once: there is one thread.
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardReleaseOnce(uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_release");
void GuardReleaseOnce(uint8_t *absl_nonnull guard) { *guard = 1; }

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  CheckMayRun(id);
  if (Either("mark")) return FailedStatement();
  if (!g_release.exists) return NoRow();
  g_release.rows.known = false;
  return absl::OkStatus();
}

// A row of `dirty` needs none of `inodes` (no foreign key: dcfs/schema.sql).
absl::Status MarkAtimeRow(Context &, InodeId id) {
  CheckMayRun(id);
  if (Either("mark-row")) return FailedStatement();
  g_release.rows.dirty = true;
  return absl::OkStatus();
}

absl::Status MarkAtimeDirty(Context &ctx, InodeId id) {
  absl::Status marked = MarkAtimeRow(ctx, id);
  if (marked.ok()) g_release.guard_advanced = true;
  return marked;
}

absl::Status EndHold(Context &, InodeId id) {
  CheckMayRun(id);
  if (Either("end-hold")) return FailedStatement();
  g_release.rows.held = false;
  return absl::OkStatus();
}

absl::StatusOr<bool> XattrsRecordedWhole(Context &, InodeId id) {
  Check(id == g_release.id, "xattrs-inode");
  if (Either("whole-fails")) {
    return Told(AnyDatabaseError(), g_release.whole_unknown);
  }
  return Either("whole");
}

// One attribute, or a failure.
absl::StatusOr<XattrSet> ReadXattrs(Context &, Request &,
                                    const FileDescriptor &fd) {
  CheckMayRead(&fd);
  // The capability is read under the statx's snapshot
  // (formal/dcfs_atime.tla, FRStat).
  Check(g_release.answered, "xattrs-before-the-statx");
  Check(!g_release.hold_ends, "read-after-the-hold");
  Check(!g_release.dead, "xattrs-of-a-dead-mounts-file");
  g_release.xattrs_read = true;
  if (Either("read-xattrs")) {
    return Told(AnyErrno(), g_release.xattrs_unread);
  }
  g_release.xattrs_answered = true;
  return XattrSet(1);
}

absl::StatusOr<bool> FillXattrs(
    Context &ctx, CacheFill snapshot, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs) {
  CheckMayRun(id);
  Check(g_release.xattrs_answered && xattrs.size() == 1, "record-the-xattrs");
  if (Either("fill-xattrs")) return FailedStatement();
  if (g_release.dead || !CanFill(ctx, snapshot, id)) return false;
  g_release.rows.xattrs = true;
  return true;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
