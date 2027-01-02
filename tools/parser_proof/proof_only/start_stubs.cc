// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of a start (harness_late_close.cc and
// harness_start_run.cc): the metadata cache and the backing filesystem. Each
// stub is the contract of the function it is linked over: any answer that it
// may give, failures included, and its change of the ghost (start_ghost.h).
#include <linux/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/proof_only/start_ghost.h"

namespace dcfs {

StartGhost g_start;

size_t StartIndex(InodeId id) {
  Check(id == kStartIds[0] || id == kStartIds[1], "another-inode");
  return id == kStartIds[0] ? 0 : 1;
}

bool Rebooted() { return g_start.db.boot == LastSeen::kAnother; }
bool IsSameInstance() {
  return g_start.db.boot == LastSeen::kThis &&
         g_start.db.mount == LastSeen::kThis;
}

bool AreIdsVouchedFor() {
  return g_start.db.ids == IdsRecord::kThis &&
         (g_start.ids != Ids::kNotShown || IsSameInstance());
}

std::string_view MappingOfThis() {
  switch (g_start.ids) {
    case Ids::kSame:
    case Ids::kOther:
    case Ids::kOtherMap:
      return "m";
    case Ids::kNotShown:
      return kIdMapNotShown;
    case Ids::kPlain:
    case Ids::kUnrecorded:
      break;
  }
  return "";
}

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
// Without the cache's mark every start forgets the attributes of the regular
// files and syncs the source, until the mark is back.
bool IsOwedByTheMark(const StartObject &object) {
  return !g_start.mark_there && object.regular;
}
// Such a start forgets all that is cached (formal/writeback.tla, DoubtsFresh).
bool IsAllDoubted() { return g_start.db.made_on_boot && !IsSameInstance(); }
bool OldIsOwed(const StartRow &row, const StartObject &object) {
  return !row.known || row.fresh || IsRecoveredNext(row) ||
         IsOwedByTheMark(object) || IsAllDoubted();
}
bool OldRestIsOwed(const StartRow &row) {
  if (IsAllDoubted()) return true;
  bool owed = IsRecoveredNext(row);
  return (!row.rest_old || (owed && row.mutation)) &&
         (!row.capability_old || (owed && (row.mutation || row.store)));
}
// A copy that the object still matches says that no read came since the open: a
// change that a power cut may undo is then an earlier one, which has its row.
bool ReadIsOwed(const StartRow &row, const StartObject &object) {
  bool by_hold = row.held && !(row.copied && object.as_copied);
  return !object.read_since || row.dirty || by_hold || IsOwedByTheMark(object);
}
bool OldIdsAreOwed(const StartRow &row) {
  return !row.ids_old || !AreIdsVouchedFor();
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
    Check(OldIsOwed(row, object), "old-attributes-not-owed");
    Check(OldRestIsOwed(row), "old-rest-not-owed");
    Check(OldIdsAreOwed(row), "old-ids-vouched-for");
    Check(ReadIsOwed(row, object), "read-not-owed");
    Check(StoreIsOwed(row, object), "store-not-owed");
  }
}
void AssumeNothingOwedIsLost() {
  for (size_t i = 0; i < kStartRows; ++i) {
    const StartRow &row = g_start.db.rows[i];
    const StartObject &object = g_start.objects[i];
    Assume(HeldIsUnknown(row) && OldIsOwed(row, object) && OldRestIsOwed(row) &&
           OldIdsAreOwed(row) && ReadIsOwed(row, object) &&
           StoreIsOwed(row, object));
  }
}

namespace {

absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

// Whether this call fails, or answers less than it could.
bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  g_start.failed = g_start.failed || fails;
  g_start.database_failed = g_start.database_failed || fails;
  return fails;
}

// Of a read of one file, its row or its hold's copy, which any start may fail.
bool ReadOfOneFails(const void *absl_nonnull name) {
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
  return AnyDatabaseError();
}

// Every write here is one of several, so in the caller's transaction.
void CheckMayWrite() {
  CheckMayRun();
  Check(g_start.transactions > 0, "write-outside-a-transaction");
}

// cache_state.closed_mountpoints, as the last start left it and as this one has
// to.
bool IsUpdate() {
  return g_start.names == Names::kUnguarded || g_start.names == Names::kOld;
}
std::string_view RecordOfTheLast() {
  switch (g_start.names) {
    case Names::kSame:
    case Names::kTakenOut:
      return "/m/";
    case Names::kNone:
    case Names::kAdded:
      return "/";
    case Names::kTaken:
      return "./";
    case Names::kOld:
      return "3";
    case Names::kUnguarded:
      break;
  }
  return "";
}
std::string_view RecordOfThis() {
  // Changes from before may be in memory alone.
  if (IsUpdate() && g_start.read_only) return "./";
  switch (g_start.names) {
    case Names::kSame:
    case Names::kAdded:
      return "/m/";
    case Names::kTakenOut:
    case Names::kOld:
      return "./";
    case Names::kTaken:
      // On another boot no program is left that had it open.
      return g_start.rebooted_before ? "/" : "./";
    case Names::kNone:
    case Names::kUnguarded:
      break;
  }
  return "/";
}

// cache_state.source_id_map, as this start has to leave it (IdMapRecord).
std::string_view IdsRecordOfThis() {
  switch (g_start.ids) {
    case Ids::kSame:
    case Ids::kOther:
    case Ids::kOtherMap:
      return "m\nunmapped shown as 65534 65533";
    case Ids::kNotShown:
      return "not shown\nunmapped shown as 65534 65533";
    case Ids::kPlain:
    case Ids::kUnrecorded:
      break;
  }
  return "";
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
  return Inlined(Fails(name) ? FailedStatement() : absl::OkStatus());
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
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &, Statements body,
                            sqlite3::Durability durability) {
  CheckMayRun();
  if (Fails("begin")) return AnyDatabaseError();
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
    Check(!g_start.files_forgotten || g_start.db.sync_owed,
          "forgotten-without-the-sync");
    CheckNothingOwedIsLost();
    CheckANewBoot(before);
  }
  if (Fails("commit")) {
    g_start.db = before;
    return AnyDatabaseError();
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
  if (ReadOfOneFails("getattr")) {
    g_start.row_not_read = true;
    raw.status = Inlined(FailedStatement());
  }
  return raw;
}

CacheFill BeginFill(const Context &) {
  g_start.fill_begun = true;
  return {.seq = 1};
}

bool CanFill(const Context &, CacheFill snapshot, InodeId id) {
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
RawStatx ReadByHandle(Context &, Request &, InodeId id) __asm__(
    "_ZN4dcfs8StatNodeERNS_7ContextERNS_7RequestEl");
RawStatx ReadByHandle(Context &, Request &, InodeId id) {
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
    raw.status = Inlined(NoRow());
  } else if (ReadOfOneFails("read")) {
    raw.status = Inlined(AnyErrno());
    if (Either("without-its-row")) raw.status = Inlined(NoRow());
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
  if (ReadOfOneFails("held-copy")) raw.status = Inlined(FailedStatement());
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
  // Or a start on the last one's mount after a crash of this one would take the
  // ids for that one's.
  Check(g_start.db.ids == IdsRecord::kNone || AreIdsVouchedFor(),
        "ids-under-another-record");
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
    "_ZN4dcfs16SetCleanShutdownERN7bedrock7sqlite310ConnectionEb");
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

// What the comparison of two texts of one size is compiled to.
int CompareBytes(const unsigned char *absl_nonnull,
                 const unsigned char *absl_nonnull, size_t) __asm__("bcmp");
int CompareBytes(const unsigned char *absl_nonnull a,
                 const unsigned char *absl_nonnull b, size_t n) {
  std::span<const unsigned char> left = SpanOf(a, n);
  std::span<const unsigned char> right = SpanOf(b, n);
  // Not std::ranges::equal, which libc++ makes a call of bcmp.
  for (size_t i = 0; i < n; ++i) {
    if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
  }
  return 0;
}
// And what the ordering of two names is.
int OrderBytes(const unsigned char *absl_nonnull,
               const unsigned char *absl_nonnull, size_t) __asm__("memcmp");
int OrderBytes(const unsigned char *absl_nonnull a,
               const unsigned char *absl_nonnull b, size_t n) {
  return CompareBytes(a, b, n);
}

Raw<bool> AnyClean(sqlite3::Connection &) __asm__(
    "_ZN4dcfs16GetCleanShutdownERN7bedrock7sqlite310ConnectionE");
Raw<bool> AnyClean(sqlite3::Connection &) {
  return {ReadStatus("get-clean"), g_start.db.clean};
}
Raw<bool> LastUnnamedRows(sqlite3::Connection &) __asm__(
    "_ZN4dcfs14GetUnnamedRowsERN7bedrock7sqlite310ConnectionE");
Raw<bool> LastUnnamedRows(sqlite3::Connection &) {
  return {ReadStatus("get-unnamed-rows"), g_start.db.unnamed_rows};
}
Raw<std::optional<std::string>> AnyBootId(sqlite3::Connection &) __asm__(
    "_ZN4dcfs9GetBootIdERN7bedrock7sqlite310ConnectionE");
Raw<std::optional<std::string>> AnyBootId(sqlite3::Connection &) {
  std::optional<std::string> boot;
  if (g_start.db.boot != LastSeen::kNone) {
    boot.emplace(1, g_start.db.boot == LastSeen::kThis ? kThisBoot : 'x');
  }
  return {ReadStatus("get-boot"), std::move(boot)};
}
Raw<std::optional<uint64_t>> AnyMountId(sqlite3::Connection &) __asm__(
    "_ZN4dcfs10GetMountIdERN7bedrock7sqlite310ConnectionE");
Raw<std::optional<uint64_t>> AnyMountId(sqlite3::Connection &) {
  std::optional<uint64_t> mount;
  if (g_start.db.mount != LastSeen::kNone) {
    mount = g_start.db.mount == LastSeen::kThis ? kThisMount : kThisMount + 1;
  }
  return {ReadStatus("get-mount"), mount};
}
Raw<std::string> ClosedNames(sqlite3::Connection &) __asm__(
    "_ZN4dcfs20GetClosedMountpointsERN7bedrock7sqlite310ConnectionE");
Raw<std::string> ClosedNames(sqlite3::Connection &) {
  return {ReadStatus("get-closed"), std::string(RecordOfTheLast())};
}
absl::Status CloseNames(sqlite3::Connection &, std::string_view names) __asm__(
    "_ZN4dcfs20SetClosedMountpointsERN7bedrock7sqlite310ConnectionENSt3__"
    "117basic_string_viewIcNS4_11char_traitsIcEEEE");
absl::Status CloseNames(sqlite3::Connection &, std::string_view names) {
  CheckMayWrite();
  Check(names == RecordOfThis(), "another-record-of-the-names");
  // No later start knows by then that a name is new to the cache.
  bool are_new = g_start.names == Names::kAdded || IsUpdate();
  Check(!are_new || g_start.sides_forgotten, "names-recorded-too-early");
  if (Fails("set-closed")) return FailedStatement();
  g_start.db.names_recorded = true;
  return absl::OkStatus();
}
Raw<std::optional<std::string>> LastIds(sqlite3::Connection &) __asm__(
    "_ZN4dcfs14GetSourceIdMapERN7bedrock7sqlite310ConnectionE");
Raw<std::optional<std::string>> LastIds(sqlite3::Connection &) {
  std::optional<std::string> last;
  if (g_start.ids == Ids::kOther) {
    last.emplace().assign("m\nunmapped shown as 65534 65532");
  } else if (g_start.ids == Ids::kOtherMap) {
    last.emplace().assign("n\nunmapped shown as 65534 65533");
  } else if (g_start.ids != Ids::kUnrecorded) {
    // Assigned: the bytes that a short text leaves are set then, and are moved.
    last.emplace().assign(IdsRecordOfThis());
  }
  return {ReadStatus("get-ids"), std::move(last)};
}
absl::Status RecordIds(sqlite3::Connection &, std::string_view ids) __asm__(
    "_ZN4dcfs14SetSourceIdMapERN7bedrock7sqlite310ConnectionENSt3__"
    "117basic_string_viewIcNS4_11char_traitsIcEEEE");
absl::Status RecordIds(sqlite3::Connection &, std::string_view ids) {
  CheckMayWrite();
  Check(ids == IdsRecordOfThis(), "another-record-of-the-ids");
  if (Fails("set-ids")) return FailedStatement();
  g_start.db.ids = IdsRecord::kThis;
  return absl::OkStatus();
}
absl::Status ForgetIds(sqlite3::Connection &) __asm__(
    "_ZN4dcfs17ForgetSourceIdMapERN7bedrock7sqlite310ConnectionE");
absl::Status ForgetIds(sqlite3::Connection &) {
  CheckMayWrite();
  if (Fails("forget-ids")) return FailedStatement();
  g_start.db.ids = IdsRecord::kNone;
  return absl::OkStatus();
}
Raw<bool> LookForTheMark(void *absl_nonnull) __asm__(
    "_ZN4dcfs9CacheMark7IsThereEv");
// It asks the file system of the cache, not the database.
Raw<bool> LookForTheMark(void *absl_nonnull) {
  if (!Fails("look-for-the-mark")) return {Inlined(0), g_start.mark_there};
  absl::Status failed = AnyErrno();
  // That is an answer: the mark is not there.
  Assume(CarriedErrno(failed) != ENOENT);
  return {Inlined(failed), g_start.mark_there};
}
absl::Status OweASync(sqlite3::Connection &, bool owed) __asm__(
    "_ZN4dcfs11SetSyncOwedERN7bedrock7sqlite310ConnectionEb");
absl::Status OweASync(sqlite3::Connection &, bool owed) {
  CheckMayWrite();
  if (Fails("owe-a-sync")) return FailedStatement();
  g_start.db.sync_owed = owed;
  return absl::OkStatus();
}
Raw<bool> OwesASync(sqlite3::Connection &) __asm__(
    "_ZN4dcfs11GetSyncOwedERN7bedrock7sqlite310ConnectionE");
Raw<bool> OwesASync(sqlite3::Connection &) {
  return {ReadStatus("owes-a-sync"), g_start.db.sync_owed};
}
Raw<bool> IsMadeOnBoot(sqlite3::Connection &) __asm__(
    "_ZN4dcfs13GetMadeOnBootERN7bedrock7sqlite310ConnectionE");
Raw<bool> IsMadeOnBoot(sqlite3::Connection &) {
  return {ReadStatus("get-made-on-boot"), g_start.db.made_on_boot};
}
absl::Status
MakeOnBoot(sqlite3::Connection &, std::optional<std::string_view> boot) __asm__(
    "_ZN4dcfs13SetMadeOnBootERN7bedrock7sqlite310ConnectionENSt3__"
    "18optionalINS4_17basic_string_viewIcNS4_11char_traitsIcEEEEEE");
absl::Status MakeOnBoot(sqlite3::Connection &,
                        std::optional<std::string_view> boot) {
  CheckMayWrite();
  Check(!boot.has_value() || (boot->size() == 1 && (*boot)[0] == kThisBoot),
        "made-on-another-boot");
  if (Fails("set-made-on-boot")) return FailedStatement();
  g_start.db.made_on_boot = boot.has_value();
  return absl::OkStatus();
}
Raw<std::vector<uint32_t>> HeldMounts(sqlite3::Connection &) __asm__(
    "_ZN4dcfs14ListHeldMountsERN7bedrock7sqlite310ConnectionE");
Raw<std::vector<uint32_t>> HeldMounts(sqlite3::Connection &) {
  return {ReadStatus("list-mounts"), {kHeldMount}};
}

absl::Status SetBoot(sqlite3::Connection &, std::string_view boot) __asm__(
    "_ZN4dcfs9SetBootIdERN7bedrock7sqlite310ConnectionENSt3__"
    "117basic_string_viewIcNS4_11char_traitsIcEEEE");
absl::Status SetBoot(sqlite3::Connection &, std::string_view boot) {
  CheckMayWrite();
  Check(boot.size() == 1 && boot[0] == kThisBoot, "another-boot-named");
  if (Fails("set-boot")) return FailedStatement();
  g_start.db.boot = LastSeen::kThis;
  return absl::OkStatus();
}
absl::Status SetMount(sqlite3::Connection &, uint64_t mount) __asm__(
    "_ZN4dcfs10SetMountIdERN7bedrock7sqlite310ConnectionEm");
absl::Status SetMount(sqlite3::Connection &, uint64_t mount) {
  CheckMayWrite();
  Check(mount == kThisMount, "another-mount-named");
  if (Fails("set-mount")) return FailedStatement();
  g_start.db.mount = LastSeen::kThis;
  return absl::OkStatus();
}
absl::Status DropHeldMount(sqlite3::Connection &, uint32_t mount) __asm__(
    "_ZN4dcfs15RemoveHeldMountERN7bedrock7sqlite310ConnectionEj");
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
// The names that RecoverDirty is about to make unknown: always one, for which
// ones they are is its statement's to say.
Raw<NamesByDirectory> LostNames(Context &, bool dead_open) __asm__(
    "_ZN4dcfs17ListNamesToForgetERNS_7ContextEb");
Raw<NamesByDirectory> LostNames(Context &, bool dead_open) {
  Check(!g_start.recovered, "lost-names-read-too-late");
  g_start.lost_names_read = true;
  g_start.lost_names_of_dead = dead_open;
  NamesByDirectory names;
  names[kLostNameIn].emplace_back(1, kLostName);
  return {ReadStatus("list-names"), std::move(names)};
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

// Every attribute and the value of every xattr is unknown. The marks stay.
absl::Status ForgetEveryOwner(Context &) {
  CheckMayWrite();
  if (Fails("forget-owners")) return FailedStatement();
  g_start.ids_forgotten = true;
  for (StartRow &row : g_start.db.rows) row.known = row.ids_old = false;
  return absl::OkStatus();
}

// The attributes alone, of the regular files alone.
absl::Status ForgetEveryFilesAttrs(Context &) {
  CheckMayWrite();
  if (Fails("forget-files")) return FailedStatement();
  g_start.files_forgotten = true;
  for (size_t i = 0; i < kStartRows; ++i) {
    if (g_start.objects[i].regular) g_start.db.rows[i].known = false;
  }
  return absl::OkStatus();
}

absl::Status UncarryDirty(Context &) {
  if (Fails("uncarry")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) row.carried = false;
  OwnCommit(false);
  return absl::OkStatus();
}

// What follows its commit may fail too (ResumeDirtyFlags).
absl::StatusOr<int64_t> CarryDirty(Context &) {
  if (Fails("carry")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) row.carried = row.dirty;
  OwnCommit(false);
  if (Fails("carried")) return AnyDatabaseError();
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
  Check(g_start.lost_names_read && g_start.lost_names_of_dead == dead_open,
        "lost-names-not-read");
  g_start.recovered = true;
  if (Fails("recover")) return AnyDatabaseError();
  for (size_t i = 0; i < kStartRows; ++i) {
    StartRow &row = g_start.db.rows[i];
    if (dead_open) HoldForTheDead(row, g_start.objects[i]);
    Recover(row);
  }
  OwnCommit(dead_open);
  if (Fails("recovered")) return AnyDatabaseError();
  return 1;
}

absl::Status RecountDirty(Context &) {
  if (Fails("recount")) return AnyDatabaseError();
  return absl::OkStatus();
}
absl::Status SetDriving(Context &, const OldestDirty &driving) {
  Check(driving.mutation == 0 && driving.atime == 0, "a-row-drives");
  if (Fails("set-driving")) return AnyDatabaseError();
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
  Check(same_instance == IsSameInstance(), "needs-of-another-instance");
  if (Fails("revise")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) {
    if (last == LastRun::kDied) row.lost = row.lost || row.grown;
    if (last == LastRun::kAnotherBoot) row.lost = false;
    if (last != LastRun::kStopped) row.grown = false;
  }
  OwnCommit(false);
  if (Fails("revised")) return AnyDatabaseError();
  return absl::OkStatus();
}

// A removal that another instance of the backing filesystem may have undone.
absl::Status DoubtUnlinkedRows(Context &) {
  CheckMayRun();
  Check(!IsSameInstance(), "count-doubted-on-the-same-instance");
  if (Fails("doubt")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) {
    if (!row.unnamed) continue;
    row.unnamed = row.known = false;
  }
  OwnCommit(false);
  return absl::OkStatus();
}

absl::StatusOr<int64_t> ForgetUnnamedRows(Context &) {
  if (Fails("sweep")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) {
    if (!row.there || !row.unnamed) continue;
    Check(IsSameInstance(), "row-gone-by-an-old-count");
    row.there = false;
    row.held = false;
  }
  OwnCommit(false);
  return 1;
}

// --- dcfs.mountpoints -------------------------------------------------------

}  // namespace dcfs

namespace bedrock {

// When a call of the backing filesystem was made: nothing here goes by it.
ClockReading FileClockNow() { return absl::UnixEpoch(); }

}  // namespace bedrock

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.

// absl::StrSplit's search for a '/' or a ',', as absl's does it, but not by
// memchr, for which stubs.cc has a contract that the parsers need.
std::string_view
FindByChar(const char &delimiter, std::string_view text, size_t pos) __asm__(
    "_ZNK4absl12lts_202608176ByChar4FindENSt3__117basic_string_viewIcNS2_"
    "11char_traitsIcEEEEm");
std::string_view FindByChar(const char &delimiter, std::string_view text,
                            size_t pos) {
  for (; pos < text.size(); ++pos) {
    if (text[pos] == delimiter) return text.substr(pos, 1);
  }
  return text.substr(text.size());
}

Raw<std::optional<NamedIn>> NameOfTheRow(Context &, InodeId id) __asm__(
    "_ZN4dcfs11PresentNameERNS_7ContextEl");
Raw<std::optional<NamedIn>> NameOfTheRow(Context &, InodeId id) {
  Check(id == kStartIds[0], "name-of-another-row");
  return {ReadStatus("present-name"),
          NamedIn{.parent = kRootInode, .name = std::string(1, kName)}};
}
Raw<bool> AnyRowBelowRoot(Context &) __asm__(
    "_ZN4dcfs15HasRowBelowRootERNS_7ContextE");
Raw<bool> AnyRowBelowRoot(Context &) {
  Check(IsUpdate(), "rows-asked-for");
  return {ReadStatus("any-row"),
          std::ranges::any_of(g_start.db.rows, &StartRow::there)};
}

// The names of a mutation's rows are not to be relied on, so before the
// recovery forgets them.
Raw<bool> AnyDoubtedRow(Context &) __asm__(
    "_ZN4dcfs13HasDoubtedRowERNS_7ContextE");
Raw<bool> AnyDoubtedRow(Context &) {
  Check(!g_start.recovered, "sides-told-too-late");
  auto status = ReadStatus("doubted-row");
  bool doubted = std::ranges::any_of(g_start.db.rows, [](const StartRow &row) {
    return IsUncarried(row) && row.mutation;
  });
  g_start.no_side_doubted = status == Inlined(0) && !doubted;
  return {status, doubted};
}
Raw<std::vector<InodeId>>
NotShownOutside(Context &, const absl::btree_set<std::string> &) __asm__(
    "_ZN4dcfs19ListNotShownOutsideERNS_7ContextERKN4absl12lts_"
    "202608179btree_setINSt3__112basic_stringIcNS5_11char_"
    "traitsIcEENS5_9allocatorIcEEEENS5_4lessISB_EENS9_ISB_EEEE");
Raw<std::vector<InodeId>> NotShownOutside(
    Context &, const absl::btree_set<std::string> &names) {
  Check(!g_start.recovered, "sides-told-too-late");
  bool has_one =
      g_start.names == Names::kSame || g_start.names == Names::kAdded ||
      g_start.names == Names::kTakenOut || g_start.names == Names::kOld;
  Check(names.size() == (has_one ? 1 : 0), "sides-of-other-names");
  std::vector<InodeId> ids;
  for (size_t i = 0; i < kStartRows; ++i) {
    if (!g_start.objects[i].shown_outside) ids.push_back(kStartIds[i]);
  }
  uintptr_t status = ReadStatus("not-outside");
  if (status == Inlined(0)) g_start.sides_told = true;
  return {status, std::move(ids)};
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

void ForgetTheAttributes(StartRow &row) {
  row.known = row.rest_old = row.capability_old = false;
}

void ForgetASide(StartRow &row) {
  ForgetTheAttributes(row);
  // Its number of links is not known any more, so no sweep takes it.
  row.unnamed = false;
}

}  // namespace

absl::Status ForgetSides(Context &, std::span<const InodeId> ids) {
  Check(g_start.sides_told, "sides-not-told");
  if (IsUpdate()) {
    Check(g_start.synced || g_start.read_only, "sides-forgotten-unsynced");
  }
  if (Fails("forget-sides")) return AnyDatabaseError();
  size_t told = 0;
  for (size_t i = 0; i < kStartRows; ++i) {
    if (!g_start.objects[i].shown_outside) ++told;
  }
  Check(ids.size() == told, "sides-of-others");
  for (InodeId id : ids) {
    Check(!ObjectOf(id).shown_outside, "sides-of-others");
    ForgetASide(RowOf(id));
  }
  OwnCommit(false);
  g_start.sides_forgotten = true;
  return absl::OkStatus();
}

// The names that tell the sides go with it. The numbers of links stay, 0 too.
absl::Status ForgetEverySide(Context &) {
  Check(g_start.sides_told || g_start.no_side_doubted ||
            g_start.names == Names::kNone || g_start.names == Names::kTaken,
        "sides-told-too-late");
  if (Fails("forget-every-side")) return AnyDatabaseError();
  for (StartRow &row : g_start.db.rows) ForgetTheAttributes(row);
  OwnCommit(false);
  return absl::OkStatus();
}

}  // namespace dcfs

namespace bedrock {

// The sync that an update owes (SyncEveryBacking): before InitRoot, so of a
// source of which nothing is known yet.
absl::Status BackingSyncfs(const FileDescriptor &) {
  dcfs::Check(dcfs::g_start.transactions == 0, "sync-in-a-transaction");
  dcfs::Check(dcfs::IsUpdate() && !dcfs::g_start.read_only,
              "synced-though-nothing-owed");
  if (dcfs::Fails("syncfs")) return dcfs::AnyErrno();
  dcfs::g_start.synced = true;
  return absl::OkStatus();
}

absl::Status BackingFsync(const FileDescriptor &) {
  if (dcfs::Fails("fsync")) {
    dcfs::g_start.synced = false;
    return dcfs::AnyErrno();
  }
  return absl::OkStatus();
}

}  // namespace bedrock

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.
Raw<struct statvfs> AnyStatvfs(const FileDescriptor &) __asm__(
    "_ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE");
Raw<struct statvfs> AnyStatvfs(const FileDescriptor &) {
  // After its syncfs: one that went read-only since the start looked, as after
  // a disk error, or that does not say, has made nothing durable for certain.
  bool gone_read_only = !g_start.read_only && Fails("gone-read-only");
  struct statvfs vfs = {};
  vfs.f_flag = g_start.read_only || gone_read_only ? ST_RDONLY : 0;
  bool fails = Fails("fstatvfs");
  if (gone_read_only || fails) g_start.synced = false;
  return {Inlined(fails ? AnyErrno() : absl::OkStatus()), vfs};
}
Raw<const FileDescriptor *absl_nonnull> SourceMount(
    const void *absl_nonnull) __asm__("_ZNK4dcfs8MountFds3GetEv");
Raw<const FileDescriptor *absl_nonnull> SourceMount(
    const void *absl_nonnull mounts) {
  // Startup has set it. Nothing looks into it but the stubs.
  return {Inlined(0), static_cast<const FileDescriptor *>(mounts)};
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
