// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of a start (harness_late_close.cc and
// harness_start_run.cc): the metadata cache and the backing filesystem. Each
// stub is the contract of the function it is linked over: any answer that it
// may give, failures included, and its change of the ghost (start_ghost.h).
#include <linux/stat.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sqlite.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/raw_answer.h"
#include "tools/parser_proof/start_ghost.h"

namespace dcfs {

StartGhost g_start;

size_t StartIndex(InodeId id) {
  Check(id == kStartIds[0] || id == kStartIds[1], "another-inode");
  return id == kStartIds[0] ? 0 : 1;
}

bool Rebooted() { return g_start.db.boot == LastSeen::kAnother; }

namespace {

using Statements = absl::FunctionRef<absl::Status()>;

// Whether the next start recovers the dirty row `row`, if no connection of an
// earlier run lives then (formal/dcfs_steps.tla, CarriedAcross).
bool IsRecoveredNext(const StartRow &row) {
  const StartDatabase &db = g_start.db;
  bool same = db.boot == LastSeen::kThis && db.mount == LastSeen::kThis;
  return row.dirty && !(same && (db.clean || row.carried));
}
bool HeldIsUnknown(const StartRow &row) { return !row.held || !row.known; }
bool OldIsOwed(const StartRow &row) {
  return !row.known || row.fresh || IsRecoveredNext(row);
}
bool OldRestIsOwed(const StartRow &row) {
  bool owed = IsRecoveredNext(row);
  return (!row.rest_old || (owed && row.mutation)) &&
         (!row.capability_old || (owed && (row.mutation || row.store)));
}
// A copy that the object still matches says that no read came since the open: a
// change that a power cut may undo is then an earlier one, which has its row.
bool ReadIsOwed(const StartRow &row, const StartObject &object) {
  bool by_hold = row.held && !(row.copied && object.as_copied);
  return !object.read_since || row.dirty || by_hold;
}
bool StoreIsOwed(const StartRow &row, const StartObject &object) {
  bool by_row = row.dirty && (row.mutation || row.store);
  return !object.stored_since || by_row || (row.held && row.written);
}

}  // namespace

void CheckNothingOwedIsLost() {
  for (size_t i = 0; i < kStartRows; ++i) {
    const StartRow &row = g_start.db.rows[i];
    const StartObject &object = g_start.objects[i];
    if (!row.there) continue;
    Check(HeldIsUnknown(row), "held-but-known");
    Check(OldIsOwed(row), "old-attributes-not-owed");
    Check(OldRestIsOwed(row), "old-rest-not-owed");
    Check(ReadIsOwed(row, object), "read-not-owed");
    Check(StoreIsOwed(row, object), "store-not-owed");
  }
}
void AssumeNothingOwedIsLost() {
  for (size_t i = 0; i < kStartRows; ++i) {
    const StartRow &row = g_start.db.rows[i];
    const StartObject &object = g_start.objects[i];
    Assume(HeldIsUnknown(row) && OldIsOwed(row) && OldRestIsOwed(row) &&
           ReadIsOwed(row, object) && StoreIsOwed(row, object));
  }
}

namespace {

absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

// Whether this call fails, or answers less than it could.
bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  g_start.failed = g_start.failed || fails;
  return fails;
}

// Before each statement.
void CheckMayRun() { Check(!g_start.ended, "statement-after-the-end"); }

// A statement fails alone, or ends the transaction that it is in.
absl::Status FailedStatement() {
  if (g_start.transactions > 0 && Either("ends-the-transaction")) {
    g_start.ended = true;
  }
  return AnyErrno();
}

// Every write here is one of several, so in the caller's transaction.
void CheckMayWrite() {
  CheckMayRun();
  Check(g_start.transactions > 0, "write-outside-a-transaction");
}

// Once the database names this boot, no later start knows that there was
// another before it, so no hold of that one may be left.
void CheckANewBoot(const StartDatabase &before) {
  if (before.boot != LastSeen::kAnother) return;
  if (g_start.db.boot == LastSeen::kAnother) return;
  for (const StartRow &row : g_start.db.rows) {
    Check(!row.held, "boot-named-with-holds-left");
  }
}

// What a function that commits by itself leaves, before it is known whether it
// succeeds.
void OwnCommit(bool durable) {
  Check(g_start.transactions == 0, "own-commit-in-a-transaction");
  CheckNothingOwedIsLost();
  g_start.durable = durable;
}

// The status of a read alone.
uintptr_t ReadStatus(const void *absl_nonnull name) {
  CheckMayRun();
  return Inlined(Fails(name) ? FailedStatement().raw_code() : 0);
}

StartRow &RowOf(InodeId id) { return g_start.db.rows[StartIndex(id)]; }
const StartObject &ObjectOf(InodeId id) {
  return g_start.objects[StartIndex(id)];
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

absl::Status
AnyTransaction(sqlite3::Connection &, Statements, sqlite3::Durability) __asm__(
    "_ZN4dcfs7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &, Statements body,
                            sqlite3::Durability durability) {
  CheckMayRun();
  if (Fails("begin")) return AnyErrno();
  StartDatabase before = g_start.db;
  ++g_start.transactions;
  absl::Status status = body();
  --g_start.transactions;
  bool outermost = g_start.transactions == 0;
  if (g_start.ended) Check(!status.ok(), "ended-but-ok");
  if (outermost) g_start.ended = false;
  if (!status.ok()) {
    g_start.db = before;
    return status;
  }
  // Before it is known whether the commit succeeds: a crash may leave the
  // database either way.
  if (outermost) {
    CheckNothingOwedIsLost();
    CheckANewBoot(before);
  }
  if (Fails("commit")) {
    g_start.db = before;
    return AnyErrno();
  }
  if (outermost) g_start.durable = durability == sqlite3::Durability::kSync;
  return absl::OkStatus();
}

int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }

Raw<bool> MutationMark(Context &, InodeId id) __asm__(
    "_ZN4dcfs15HasMutationMarkERNS_7ContextEl");
Raw<bool> MutationMark(Context &, InodeId id) {
  const StartRow &row = RowOf(id);
  return {ReadStatus("mutation-mark"), row.dirty && row.mutation};
}

// absl::StatusOr<CachedAttr>.
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): AnyAttr sets it.
struct RawAttr {
  uintptr_t status;
  CachedAttr value;
};
RawAttr AnyAttr(Context &,
                InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr AnyAttr(Context &, InodeId id) {
  constexpr int kNoRow = static_cast<int>(absl::StatusCode::kNotFound);
  CheckMayRun();
  RawAttr raw;
  // Any value, the padding too: a load of the time's second half takes some.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(0);
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  std::construct_at(&raw.value.times, StatxTimeSet{});
  raw.value.valid = RowOf(id).known;
  if (!RowOf(id).there) raw.status = Inlined(kNoRow);
  if (Fails("getattr")) {
    g_start.row_not_read = true;
    raw.status = Inlined(FailedStatement().raw_code());
  }
  return raw;
}

FillSnapshot BeginFill(const Context &) {
  g_start.fill_begun = true;
  return {.seq = 1};
}

bool CanFill(const Context &, FillSnapshot snapshot, InodeId id) {
  Check(g_start.fill_begun && snapshot.seq == 1, "fill-snapshot");
  return ObjectOf(id).fill_allowed;
}

namespace {

// What a failed open by handle may do to the database besides, in commits of
// its own (dcfs/backing.cc: VerifyBackingIdentity, ForgetIfGone). It asks the
// directories above whether the object is gone, so it may be done to any row.
void MayForgetOrAdopt(StartRow &row) {
  if (Either("forgotten")) {
    // The hold goes with it. A dirty row stays.
    row.there = false;
    row.held = false;
  } else if (Either("marked-unknown")) {
    row.known = false;
  } else if (row.known && Either("adopted")) {
    // ReconcileAttrs, of a row that says other than its object.
    row.fresh = true;
    row.rest_old = row.rest_old && Either("rest-kept");
  }
}

}  // namespace

// The open by handle and the statx. The inode number says whose the answer is.
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx ReadByHandle(Context &,
                      InodeId id) __asm__("_ZN4dcfs8StatNodeERNS_7ContextEl");
RawStatx ReadByHandle(Context &, InodeId id) {
  Check(g_start.transactions == 0, "read-in-a-transaction");
  Check(g_start.fill_begun, "read-before-the-snapshot");
  size_t i = StartIndex(id);
  StartRow &row = g_start.db.rows[i];
  Check(!Rebooted(), "read-after-a-reboot");
  Check(!(row.dirty && row.mutation), "read-of-a-mutations-row");
  g_start.read[i] = true;
  RawStatx raw = {.status = Inlined(0), .value = {}};
  raw.value.stx_ino = static_cast<uint64_t>(id);
  raw.value.stx_nlink = g_start.objects[i].links;
  if (!row.there) {
    raw.status = Inlined(NoRow().raw_code());
  } else if (Fails("read")) {
    raw.status = Inlined(AnyErrno().raw_code());
    if (Either("without-its-row")) raw.status = Inlined(NoRow().raw_code());
    for (StartRow &any : g_start.db.rows) MayForgetOrAdopt(any);
    CheckNothingOwedIsLost();
  }
  return raw;
}

bool StatxTimesAreTimes(const struct statx &stx) {
  return ObjectOf(static_cast<InodeId>(stx.stx_ino)).times_are_times;
}

// absl::StatusOr<std::optional<CachedAttr>>.
struct RawCopy {
  uintptr_t status;
  std::optional<CachedAttr> value;
};
RawCopy AnyCopy(Context &,
                InodeId id) __asm__("_ZN4dcfs8HeldCopyERNS_7ContextEl");
RawCopy AnyCopy(Context &, InodeId id) {
  CheckMayRun();
  const StartRow &row = RowOf(id);
  RawCopy raw = {.status = Inlined(0), .value = CachedAttr{}};
  raw.value->valid = row.copied;
  raw.value->backing_ino = static_cast<uint64_t>(id);
  if (!row.held) raw.value.reset();
  if (Fails("held-copy")) raw.status = Inlined(FailedStatement().raw_code());
  return raw;
}

bool SameAttrs(const CachedAttr &attr, const struct statx &stx) {
  Check(attr.backing_ino == stx.stx_ino, "copy-of-another");
  InodeId id = static_cast<InodeId>(stx.stx_ino);
  // What a hold without a copy has in its columns means nothing.
  if (!attr.valid) return Either("no-copy-but-same");
  return ObjectOf(id).as_copied;
}

// NOLINTEND(misc-use-internal-linkage)

absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayWrite();
  Check(stx.stx_ino == static_cast<uint64_t>(id), "attributes-of-another");
  Check(ObjectOf(id).fill_allowed, "record-not-allowed");
  if (Fails("update")) return FailedStatement();
  StartRow &row = RowOf(id);
  if (!row.there) return NoRow();
  // A statx whose times are no times leaves them unknown.
  row.known = ObjectOf(id).times_are_times;
  row.fresh = true;
  return absl::OkStatus();
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  CheckMayWrite();
  if (Fails("mark-unknown")) return FailedStatement();
  StartRow &row = RowOf(id);
  if (!row.there) return NoRow();
  row.known = false;
  return absl::OkStatus();
}

// A row that is there keeps its reason.
absl::Status MarkAtimeDirty(Context &, InodeId id) {
  CheckMayWrite();
  if (Fails("mark-atime")) return FailedStatement();
  StartRow &row = RowOf(id);
  // Only where it could not be asked whether the row went. Such a dirty row
  // costs nothing: a recovery skips it, and a sync point clears it.
  Check(row.there || g_start.row_not_read, "mark-of-a-row-that-went");
  if (!row.dirty) {
    row.dirty = true;
    row.mutation = row.store = row.carried = row.grown = row.lost = false;
  }
  return absl::OkStatus();
}

absl::Status EndHold(Context &, InodeId id) {
  CheckMayWrite();
  if (Fails("end-hold")) return FailedStatement();
  RowOf(id).held = false;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.
// dcfs/migrate.h's: its library is not visible here.
absl::Status SetClean(sqlite3::Connection &, bool clean) __asm__(
    "_ZN4dcfs16SetCleanShutdownERNS_7sqlite310ConnectionEb");
absl::Status SetClean(sqlite3::Connection &, bool clean) {
  CheckMayWrite();
  if (Fails("set-clean")) return FailedStatement();
  g_start.db.clean = clean;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

// --- What StartRun calls besides --------------------------------------------

namespace {

bool IsUncarried(const StartRow &row) { return row.dirty && !row.carried; }

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.

// A text of a log line that is one of two (log_stubs.cc has the others).
void *absl_nonnull
LogEither(void *absl_nonnull message, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIPKcEERS2_RKT_");
void *absl_nonnull LogEither(void *absl_nonnull message,
                             const void *absl_nonnull) {
  return message;
}

// What the comparison of two boot ids is compiled to.
int CompareBytes(const unsigned char *absl_nonnull,
                 const unsigned char *absl_nonnull, size_t) __asm__("bcmp");
int CompareBytes(const unsigned char *absl_nonnull a,
                 const unsigned char *absl_nonnull b, size_t n) {
  Check(n == 1, "another-size-of-boot-id");
  return *a == *b ? 0 : 1;
}

Raw<bool> AnyClean(sqlite3::Connection &) __asm__(
    "_ZN4dcfs16GetCleanShutdownERNS_7sqlite310ConnectionE");
Raw<bool> AnyClean(sqlite3::Connection &) {
  return {ReadStatus("get-clean"), g_start.db.clean};
}
Raw<std::optional<std::string>> AnyBootId(sqlite3::Connection &) __asm__(
    "_ZN4dcfs9GetBootIdERNS_7sqlite310ConnectionE");
Raw<std::optional<std::string>> AnyBootId(sqlite3::Connection &) {
  std::optional<std::string> boot;
  if (g_start.db.boot != LastSeen::kNone) {
    boot.emplace(1, g_start.db.boot == LastSeen::kThis ? kThisBoot : 'x');
  }
  return {ReadStatus("get-boot"), std::move(boot)};
}
Raw<std::optional<uint64_t>> AnyMountId(sqlite3::Connection &) __asm__(
    "_ZN4dcfs10GetMountIdERNS_7sqlite310ConnectionE");
Raw<std::optional<uint64_t>> AnyMountId(sqlite3::Connection &) {
  std::optional<uint64_t> mount;
  if (g_start.db.mount != LastSeen::kNone) {
    mount = g_start.db.mount == LastSeen::kThis ? kThisMount : kThisMount + 1;
  }
  return {ReadStatus("get-mount"), mount};
}
Raw<std::vector<int64_t>> NoClosedMountpoints(sqlite3::Connection &) __asm__(
    "_ZN4dcfs20GetClosedMountpointsERNS_7sqlite310ConnectionE");
Raw<std::vector<int64_t>> NoClosedMountpoints(sqlite3::Connection &) {
  return {ReadStatus("get-closed"), {}};
}
Raw<std::vector<uint32_t>> HeldMounts(sqlite3::Connection &) __asm__(
    "_ZN4dcfs14ListHeldMountsERNS_7sqlite310ConnectionE");
Raw<std::vector<uint32_t>> HeldMounts(sqlite3::Connection &) {
  return {ReadStatus("list-mounts"), {kHeldMount}};
}

absl::Status SetBoot(sqlite3::Connection &, std::string_view boot) __asm__(
    "_ZN4dcfs9SetBootIdERNS_7sqlite310ConnectionENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEE");
absl::Status SetBoot(sqlite3::Connection &, std::string_view boot) {
  CheckMayWrite();
  Check(boot.size() == 1 && boot[0] == kThisBoot, "another-boot-named");
  if (Fails("set-boot")) return FailedStatement();
  g_start.db.boot = LastSeen::kThis;
  return absl::OkStatus();
}
absl::Status SetMount(sqlite3::Connection &, uint64_t mount) __asm__(
    "_ZN4dcfs10SetMountIdERNS_7sqlite310ConnectionEm");
absl::Status SetMount(sqlite3::Connection &, uint64_t mount) {
  CheckMayWrite();
  Check(mount == kThisMount, "another-mount-named");
  if (Fails("set-mount")) return FailedStatement();
  g_start.db.mount = LastSeen::kThis;
  return absl::OkStatus();
}
absl::Status DropHeldMount(sqlite3::Connection &, uint32_t mount) __asm__(
    "_ZN4dcfs15RemoveHeldMountERNS_7sqlite310ConnectionEj");
absl::Status DropHeldMount(sqlite3::Connection &, uint32_t mount) {
  CheckMayWrite();
  Check(mount == kHeldMount && Rebooted(), "live-mount-dropped");
  if (Fails("drop-mount")) return FailedStatement();
  g_start.db.held_mount = false;
  return absl::OkStatus();
}

// The rows that RecoverDirty is about to forget, each list in inode order.
Raw<RowsToRecover> RecoveredRows(Context &) __asm__(
    "_ZN4dcfs17ListRowsToRecoverERNS_7ContextE");
Raw<RowsToRecover> RecoveredRows(Context &) {
  RowsToRecover rows;
  for (size_t i = 0; i < kStartRows; ++i) {
    const StartRow &row = g_start.db.rows[i];
    if (!IsUncarried(row)) continue;
    (row.mutation ? rows.mutated : rows.accessed).push_back(kStartIds[i]);
  }
  return {ReadStatus("list-rows"), std::move(rows)};
}
Raw<std::vector<HeldRow>> HeldRows(Context &) __asm__(
    "_ZN4dcfs8ListHeldERNS_7ContextE");
Raw<std::vector<HeldRow>> HeldRows(Context &) {
  std::vector<HeldRow> held;
  // Not to grow: crux cannot copy the padding of a row.
  held.reserve(kStartRows);
  for (size_t i = 0; i < kStartRows; ++i) {
    const StartRow &row = g_start.db.rows[i];
    if (!row.held) continue;
    held.push_back({.id = kStartIds[i], .written = row.written});
  }
  return {ReadStatus("list-held"), std::move(held)};
}

// NOLINTEND(misc-use-internal-linkage)

absl::Status UncarryDirty(Context &) {
  if (Fails("uncarry")) return AnyErrno();
  for (StartRow &row : g_start.db.rows) row.carried = false;
  OwnCommit(false);
  return absl::OkStatus();
}

// What follows its commit may fail too (ResumeDirtyFlags).
absl::StatusOr<int64_t> CarryDirty(Context &) {
  if (Fails("carry")) return AnyErrno();
  for (StartRow &row : g_start.db.rows) row.carried = row.dirty;
  OwnCommit(false);
  if (Fails("carried")) return AnyErrno();
  return 0;
}

namespace {

// kSqlDeadOpenHold, kSqlDeadOpenMark and kSqlDeadOpenOpensHolds.
void HoldForTheDead(StartRow &row, const StartObject &object) {
  Check(!row.carried, "dead-open-with-a-carried-row");
  if (row.there && row.dirty && row.mutation && object.regular) {
    row.held = true;
  }
  if (!row.held) return;
  row.dirty = row.mutation = true;
  row.store = false;
  row.grown = !row.lost;
  row.copied = row.written = false;
  g_start.db.clean = false;
}

void Recover(StartRow &row) {
  if (!IsUncarried(row)) return;
  row.known = false;
  if (row.mutation) row.rest_old = false;
  if (row.mutation || row.store) row.capability_old = false;
}

}  // namespace

absl::StatusOr<int64_t> RecoverDirty(Context &, bool dead_open) {
  if (Fails("recover")) return AnyErrno();
  for (size_t i = 0; i < kStartRows; ++i) {
    StartRow &row = g_start.db.rows[i];
    if (dead_open) HoldForTheDead(row, g_start.objects[i]);
    Recover(row);
  }
  OwnCommit(dead_open);
  if (Fails("recovered")) return AnyErrno();
  return 1;
}

absl::Status RecountDirty(Context &) {
  if (Fails("recount")) return AnyErrno();
  return absl::OkStatus();
}
absl::Status SetDriving(Context &, const OldestDirty &driving) {
  Check(driving.mutation == 0 && driving.atime == 0, "a-row-drives");
  if (Fails("set-driving")) return AnyErrno();
  return absl::OkStatus();
}

absl::Status MarkUnseenStore(Context &, InodeId id) {
  CheckMayWrite();
  if (Fails("mark-store")) return FailedStatement();
  StartRow &row = RowOf(id);
  if (!row.dirty) {
    row.mutation = row.carried = row.lost = false;
    row.dirty = true;
  }
  row.store = !row.mutation;
  row.grown = !row.lost;
  return absl::OkStatus();
}

// Two transactions, and a read of what is untold.
absl::Status ReviseNeeds(Context &, LastRun last, bool same_instance) {
  bool is_same =
      g_start.db.boot == LastSeen::kThis && g_start.db.mount == LastSeen::kThis;
  Check(same_instance == is_same, "needs-of-another-instance");
  if (Fails("revise")) return AnyErrno();
  for (StartRow &row : g_start.db.rows) {
    if (last == LastRun::kDied) row.lost = row.lost || row.grown;
    if (last == LastRun::kAnotherBoot) row.lost = false;
    if (last != LastRun::kStopped) row.grown = false;
  }
  OwnCommit(false);
  if (Fails("revised")) return AnyErrno();
  return absl::OkStatus();
}

absl::StatusOr<int64_t> ForgetUnnamedRows(Context &) {
  if (Fails("sweep")) return AnyErrno();
  for (size_t i = 0; i < kStartRows; ++i) {
    if (!g_start.objects[i].unnamed) continue;
    g_start.db.rows[i].there = false;
    g_start.db.rows[i].held = false;
  }
  OwnCommit(false);
  return 1;
}

}  // namespace dcfs
