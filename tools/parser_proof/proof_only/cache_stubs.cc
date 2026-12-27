// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs's metadata cache for the proofs of functions that read the
// backing filesystem and record what they read. Each stub is the contract
// of the function it is linked over: it gives any answer that the
// function may, changes the one row of the ghost (cache_ghost.h) as the
// function changes the database, and checks what it is asked for. SQLite is
// not proved here: that UpdateAttr does what its stub says is for the test of
// its every case (dcfs/testonly/sql_exhaustive.h; MarkAttrsUnknown is what it
// calls where a time is no time), and that CanFill answers rightly for
// dcfs/fill_guards_test.cc.
#include <linux/stat.h>

#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

CacheGhost g_cache;

namespace {

bool SameTime(const struct statx_timestamp &one,
              const struct statx_timestamp &other) {
  return one.tv_sec == other.tv_sec && one.tv_nsec == other.tv_nsec;
}

}  // namespace

bool IsTheStatx(const struct statx &stx) {
  const struct statx &answer = g_cache.stx;
  return stx.stx_size == answer.stx_size && stx.stx_nlink == answer.stx_nlink &&
         stx.stx_mode == answer.stx_mode && stx.stx_uid == answer.stx_uid &&
         stx.stx_gid == answer.stx_gid &&
         SameTime(stx.stx_atime, answer.stx_atime) &&
         SameTime(stx.stx_mtime, answer.stx_mtime) &&
         SameTime(stx.stx_ctime, answer.stx_ctime);
}

namespace {

// What every later request, and the next start, may find in the database. Asked
// before it is known whether the commit succeeds: a power cut may leave the
// database either way.
void CheckWhatIsCommitted() {
  if (!g_cache.row.known || !g_cache.row.recorded) return;
  Check(!g_cache.unseen, "known-though-stored-to-unseen");
  Check(g_cache.stx.stx_nlink != 0, "known-though-removed");
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// BEGIN or SAVEPOINT, `body`, and COMMIT or RELEASE: each of the two may fail,
// and a body's error or theirs leaves the row as it was. A ROLLBACK that fails
// too leaves the changed row in the open transaction, which is not modelled:
// no statement reads it, since none runs before a rollback has succeeded, and
// the outer transaction then fails (dcfs/sqlite.h, undo_failed_).
absl::Status
AnyTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN4dcfs7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &,
                            absl::FunctionRef<absl::Status()> body,
                            sqlite3::Durability) {
  if (Either("begin")) return AnyErrno();
  AttrRow before = g_cache.row;
  ++g_cache.transactions;
  absl::Status status = body();
  --g_cache.transactions;
  if (g_cache.transactions == 0) g_cache.may_record = false;
  if (!status.ok()) {
    g_cache.row = before;
    return status;
  }
  if (g_cache.transactions == 0) CheckWhatIsCommitted();
  if (Either("commit")) {
    g_cache.row = before;
    return AnyErrno();
  }
  return absl::OkStatus();
}

FillSnapshot BeginFill(const Context &) {
  Check(!g_cache.asked, "snapshot-after-the-statx");
  g_cache.snapshot = Any64("snapshot");
  g_cache.has_snapshot = true;
  return {.seq = g_cache.snapshot};
}

bool CanFill(const Context &, FillSnapshot snapshot, InodeId id) {
  Check(g_cache.has_snapshot && snapshot.seq == g_cache.snapshot,
        "fill-snapshot");
  Check(id == g_cache.id, "fill-inode");
  Check(g_cache.transactions > 0 || g_cache.no_read_since_the_fill,
        "fill-asked-outside");
  g_cache.may_record = g_cache.fill_allowed;
  return g_cache.fill_allowed;
}

bool StatxTimesAreTimes(const struct statx &stx) {
  Check(IsTheStatx(stx), "times-of-the-statx");
  return g_cache.times_are_times;
}

// A statx whose times are no times marks the row unknown and leaves the rest.
absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  Check(id == g_cache.id, "record-inode");
  Check(IsTheStatx(stx), "record-the-statx");
  Check(g_cache.may_record, "record-not-allowed");
  if (Either("update")) return AnyErrno();
  if (g_cache.times_are_times) {
    g_cache.row.known = g_cache.row.recorded = true;
  } else {
    g_cache.row.known = false;
  }
  return absl::OkStatus();
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  Check(id == g_cache.id, "mark-inode");
  if (Either("mark")) return AnyErrno();
  g_cache.row.known = false;
  return absl::OkStatus();
}

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// absl::StatusOr<struct statx> as it lies in memory (io_stubs.cc, RawStat).
struct RawStatx {
  uintptr_t status;
  struct statx value;
};

RawStatx AnyStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx AnyStatx(DirFd, std::string_view, int, unsigned int) {
  constexpr auto kInlined = [](int code) {
    return (static_cast<uintptr_t>(code) << 2) + 1;
  };
  // A statx may wait for a disk: none in a transaction.
  Check(g_cache.transactions == 0, "statx-in-a-transaction");
  Check(!g_cache.asked, "a-second-statx");
  g_cache.asked = true;
  RawStatx raw = {.status = kInlined(0), .value = g_cache.stx};
  if (Either("statx")) {
    raw.status = kInlined(AnyErrno().raw_code());
  } else {
    g_cache.answered = true;
  }
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
