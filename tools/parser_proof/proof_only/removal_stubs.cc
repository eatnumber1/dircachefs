// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a removal (harness_remove_child.cc): the
// metadata cache, the backing filesystem, the caller and the reply. Each stub
// is the contract of the function it is linked over: any answer that it may
// give, failures included, and its change of the ghost (removal_ghost.h).
#include <asm-generic/errno.h>
#include <linux/capability.h>
#include <linux/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/written_files.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/removal_ghost.h"

namespace dcfs {

RemovalGhost g_removal;

using Kind = LookupResult::Kind;
using FdRef = absl::optional_ref<const FileDescriptor>;
using Statements = absl::FunctionRef<absl::Status()>;

namespace {

bool IsAboutToChange() {
  return g_removal.in_flight && !g_removal.backing.asked;
}

bool MayBeStoredTo() {
  return Any(g_removal.open, g_removal.written, g_removal.unseen_besides,
             g_removal.child_suspect);
}

}  // namespace

ObjectState ParentIn(const Database &db) {
  const Backing &backing = g_removal.backing;
  return {.is_dir = true,
          .change_unsynced = g_removal.parent_unsynced || backing.changed,
          .in_flight = g_removal.in_flight,
          .about_to_change = IsAboutToChange(),
          .unseen = g_removal.parent_suspect,
          .row = db.parent_row,
          .known = db.parent.known,
          .current = db.parent.fresh || !backing.changed,
          .dirty = db.parent_dirty};
}
ObjectState ChildIn(const Database &db) {
  const Backing &backing = g_removal.backing;
  return {.on_nfs = g_removal.on_nfs,
          .is_dir = g_removal.is_dir,
          .links = backing.links,
          .change_unsynced = g_removal.child_unsynced || backing.changed,
          .store_unsynced = g_removal.child_store_unsynced,
          .in_flight = g_removal.in_flight,
          .about_to_change = IsAboutToChange(),
          .open = g_removal.open,
          .written = g_removal.written,
          .unseen = MayBeStoredTo(),
          .unrecorded = g_removal.unrecorded,
          .row = db.child_row,
          .known = db.child.known,
          .current = db.child.fresh || !backing.changed,
          .row_links = db.child_links,
          .dirty = db.child_dirty,
          .store_row = db.child_store_row,
          .held = db.child_held,
          .held_written = db.child_held_written};
}
NameState NameIn(const Database &db) {
  return {.there = g_removal.backing.name,
          .directory_row = db.parent_row,
          .directory_dirty = db.parent_dirty,
          .about_to_change = IsAboutToChange(),
          .says = db.name};
}

namespace {

void AssumeClause(bool holds, std::string_view) { Assume(holds); }
// (`name` is a whole literal.)
void CheckClause(bool holds, std::string_view name) {
  Check(holds, name.data());
}

}  // namespace

void AssumeTheInvariant() {
  EachClause(ParentIn(g_removal.db), AssumeClause);
  EachClause(ChildIn(g_removal.db), AssumeClause);
  EachClause(NameIn(g_removal.db), AssumeClause);
  EachClauseOnDisk(ParentIn(g_removal.on_disk), AssumeClause);
  EachClauseOnDisk(ChildIn(g_removal.on_disk), AssumeClause);
  EachClauseOnDisk(NameIn(g_removal.on_disk), AssumeClause);
}

void CheckTheDatabaseIsTrue() {
  EachClause(ParentIn(g_removal.db), CheckClause);
  EachClause(ChildIn(g_removal.db), CheckClause);
  EachClause(NameIn(g_removal.db), CheckClause);
  EachClauseOnDisk(ParentIn(g_removal.on_disk), CheckClause);
  EachClauseOnDisk(ChildIn(g_removal.on_disk), CheckClause);
  EachClauseOnDisk(NameIn(g_removal.on_disk), CheckClause);
  if (g_removal.db.child_row || g_removal.forgotten) return;
  Check(!g_removal.open, "row-deleted-of-an-open-file");
  Check(g_removal.backing.links == 0 || g_removal.is_dir,
        "row-deleted-of-a-live-file");
}

// NotFound, with no text.
absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

// Whether this call fails, or answers less than it could.
bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  g_removal.failed = g_removal.failed || fails;
  return fails;
}

namespace {

// Whether the request is before its phase 1, where a step that fails ends it.
bool MayStillEnd() { return !g_removal.in_flight && !g_removal.backing.asked; }

}  // namespace

// `failed`, which the caller must be told of if it ends the request.
absl::Status Told(absl::Status failed) {
  if (MayStillEnd()) {
    Check(g_removal.error == 0, "goes-on-after-a-failure");
    g_removal.error = StatusToErrno(failed);
  }
  return failed;
}

// An error of phase 2, which the caller must be told of whatever fails after.
absl::Status FailedSyscall() {
  absl::Status failed = AnyErrno();
  g_removal.error = StatusToErrno(failed);
  return failed;
}

void Committed(bool durable) {
  if (!durable && !Either("reaches-the-disk")) return;
  g_removal.on_disk = g_removal.db;
  g_removal.disk_has_a_failed_one = false;
}
void FailedCommit(const Database &before) {
  if (Either("fails-but-reaches-the-disk")) {
    g_removal.on_disk = g_removal.db;
    g_removal.disk_has_a_failed_one = true;
  }
  g_removal.db = before;
}

namespace {

// A statement fails alone, or ends the transaction that it is in.
absl::Status FailedStatement() {
  if (Either("ends-the-transaction")) g_removal.ended = true;
  return AnyDatabaseError();
}

// A row takes with it what hangs off it, but for the dirty row (schema.sql).
void DeleteChildRow(Database &db) {
  db.child_row = false;
  db.child.known = false;
  db.child_held = false;
  db.child_held_written = false;
  if (db.name == Kind::kFound) db.name = Kind::kUnknown;
}

}  // namespace

// What a failure to open or to read `id` by its handle may do besides: its row
// goes, and what the database knows by it.
void MayForget(InodeId id) {
  if (!Either("forgotten")) return;
  Check(g_removal.transactions == 0, "forgotten-in-a-transaction");
  Database &db = g_removal.db;
  Database before = db;
  bool fails = Either("forget-fails");
  if (id == g_removal.child) {
    DeleteChildRow(db);
    g_removal.forgotten = g_removal.forgotten || !fails;
  } else {
    db.parent_row = false;
    db.parent.known = false;
    db.name = Kind::kUnknown;
  }
  if (fails) {
    FailedCommit(before);
  } else {
    Committed(Either("forgotten-durably"));
  }
  CheckTheDatabaseIsTrue();
}

void CheckMayRemove(const Mutation &mutation, uint32_t caller, InodeId parent) {
  // (Else it is compared with the kernel's.)
  if (g_removal.begun) {
    CheckNames(mutation, g_removal.parent);
    CheckNames(mutation, g_removal.child);
  }
  Check(caller == g_removal.caller, "unlink-caller");
  Check(parent == g_removal.parent, "unlink-parent");
  Check(g_removal.transactions == 0, "unlink-in-a-transaction");
  Check(g_removal.in_flight, "unlink-before-phase-1");
  Check(g_removal.db.name == Kind::kUnknown, "unlink-name-cached");
  Check(!g_removal.db.parent.known && !g_removal.db.child.known,
        "unlink-attributes-cached");
  Check(!g_removal.backing.asked, "a-second-unlink");
  Check(g_removal.error == 0, "goes-on-after-a-failure");
  g_removal.failed_before = g_removal.failed;
}

namespace {

// Before each read of the backing filesystem in phase 3.
void CheckMayRead() {
  Check(g_removal.in_flight, "statx-after-the-mutation");
  Check(g_removal.transactions == 0, "statx-in-a-transaction");
}

// The child's slots in dcfs's tables: its id, then the kernel's lookups of it,
// or its BackingFile, which begins with its FileDescriptor, a number (the rest
// zero: no registration, no writer).
// Enough: the find's caller reads no field past the last of it.
constexpr size_t kRestOfBackingFile = 124;
struct {
  InodeId id = kRemovedChild;
  uint64_t count = 1;
} g_lookups;
struct {
  InodeId id = kRemovedChild;
  int fd = -1;
  char rest[kRestOfBackingFile] = {};
} g_open;
constexpr signed char kFull = 1;

// The row of an object that had none, as the insert of a lookup leaves it: any
// that has the invariant.
void InsertChildRow() {
  Database &db = g_removal.db;
  g_removal.forgotten = false;
  db.child_row = true;
  db.child = {.known = Either("inserted-known"), .fresh = true};
  db.child_links = Any32("inserted-links");
  db.child_dirty = db.child_dirty || Either("inserted-dirty");
  db.child_held = !g_removal.is_dir && Either("inserted-held");
  db.child_held_written = Either("inserted-written-hold");
  EachClause(ChildIn(db), AssumeClause);
}

// The commit of a record that is not needed: it may fail.
void MayFail(const Database &before) {
  if (Either("record-fails")) {
    FailedCommit(before);
  } else {
    Committed(false);
  }
}

// What a lookup records of the name, or not.
void MayRecordTheName(Kind kind) {
  if (!g_removal.db.parent_row || !Either("recorded")) return;
  Database before = g_removal.db;
  g_removal.db.name = kind;
  MayFail(before);
}

// Before each statement.
void CheckMayRun() { Check(!g_removal.ended, "statement-after-the-end"); }

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

using sqlite3::Durability;
absl::Status
AnyTransaction(sqlite3::Connection &, Statements, Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &, Statements body,
                            sqlite3::Durability durability) {
  CheckMayRun();
  if (Fails("begin")) return AnyDatabaseError();
  Database before = g_removal.db;
  ++g_removal.transactions;
  absl::Status status = body();
  --g_removal.transactions;
  bool outermost = g_removal.transactions == 0;
  if (g_removal.ended) Check(!status.ok(), "ended-but-ok");
  if (outermost) g_removal.ended = false;
  if (!status.ok()) {
    g_removal.db = before;
    return status;
  }
  if (outermost) CheckTheDatabaseIsTrue();
  if (Fails("commit")) {
    if (outermost) {
      FailedCommit(before);
    } else {
      g_removal.db = before;
    }
    return AnyDatabaseError();
  }
  if (outermost) Committed(durability == sqlite3::Durability::kSync);
  return absl::OkStatus();
}

bool InATransaction(const sqlite3::Connection &) __asm__(
    "_ZNK7bedrock7sqlite310Connection13InTransactionEv");
bool InATransaction(const sqlite3::Connection &) {
  return g_removal.transactions > 0 && !g_removal.ended;
}

int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }

// absl::StatusOr<CachedAttr> as it lies in memory: an error has a value here
// too (io_stubs.cc, RawStat).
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
  Check(id == g_removal.parent || id == g_removal.child, "getattr-inode");
  bool of_child = id == g_removal.child;
  // A row that cannot be read ends the request only before its lookup.
  bool ends = MayStillEnd() && !g_removal.looked_up;
  RawAttr raw;
  // Any value, the padding too: a load of the time's second half takes some.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(0);
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  std::construct_at(&raw.value.times, StatxTimeSet{});
  raw.value.valid =
      of_child ? g_removal.db.child.known : g_removal.db.parent.known;
  raw.value.backing_ino = static_cast<uint64_t>(id);
  raw.value.st.st_nlink = of_child ? g_removal.db.child_links : 1;
  if (of_child ? !g_removal.db.child_row
               : !g_removal.db.parent_row || Fails("no-row")) {
    raw.status = Inlined(kNoRow);
    if (ends) g_removal.error = ESTALE;
  }
  // A read's failure too may end the transaction (SQLITE_IOERR, SQLITE_NOMEM:
  // sqlite3VdbeHalt, SQLite 3.53.4).
  if (Fails("getattr")) {
    absl::Status failed =
        g_removal.transactions > 0 ? FailedStatement() : AnyDatabaseError();
    raw.status = Inlined(failed);
    if (ends) g_removal.error = StatusToErrno(failed);
  }
  g_removal.row_unread =
      Any(g_removal.row_unread,
          All(raw.status != Inlined(0), !g_removal.backing.asked));
  return raw;
}

absl::StatusOr<SubvolumeRow> GetSubvolume(Context &, InodeId) {
  if (Fails("subvolume")) return AnyDatabaseError();
  if (Either("no-subvolume")) {
    // The stub's nodeid is a stale one.
    if (MayStillEnd()) g_removal.error = ESTALE;
    return NoRow();
  }
  return SubvolumeRow{};
}

// absl::StatusOr<LookupResult> as it lies in memory (RawAttr).
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): NameLookup sets it.
struct RawLookup {
  uintptr_t status;
  LookupResult value;
};
RawLookup
NameLookup(Context &, Request &, InodeId parent, std::string_view) __asm__(
    "_ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__117basic"
    "_string_viewIcNS4_11char_traitsIcEEEE");
// The name is what the backing filesystem has, or an error; what it records of
// it, it may fail to.
RawLookup NameLookup(Context &, Request &, InodeId parent, std::string_view) {
  Check(parent == g_removal.parent, "lookup-parent");
  Check(g_removal.transactions == 0, "lookup-in-a-transaction");
  RawLookup raw;
  // Any value, the padding too: RemoveChild copies the whole result.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(0);
  raw.value.id = 0;
  if (Fails("lookup")) {
    MayForget(parent);
    raw.status = Inlined(Told(AnyErrno()));
    raw.value.kind = Kind::kUnknown;
    return raw;
  }
  if (!g_removal.backing.name) {
    MayRecordTheName(Kind::kNegative);
    if (MayStillEnd()) g_removal.error = ENOENT;
    raw.value.kind = Kind::kNegative;
    return raw;
  }
  if (Either("refused")) {
    // As a mount point.
    if (MayStillEnd()) g_removal.error = EBUSY;
    raw.value.kind = Kind::kRefused;
    raw.value.id = -1;
    return raw;
  }
  if (!g_removal.db.child_row) {
    Database before = g_removal.db;
    bool forgotten = g_removal.forgotten;
    InsertChildRow();
    if (Fails("insert")) {
      FailedCommit(before);
      g_removal.forgotten = forgotten;
      raw.status = Inlined(Told(AnyErrno()));
      raw.value.kind = Kind::kUnknown;
      return raw;
    }
    Committed(false);
  }
  MayRecordTheName(Kind::kFound);
  g_removal.looked_up = true;
  raw.value.kind = Kind::kFound;
  raw.value.id = g_removal.child;
  return raw;
}

// Phase 1: durable before it returns, or nothing of it that dcfs knows of.
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       Statements body, DirtyNeeds,
                                       std::span<const InodeId>) {
  Database before = g_removal.db;
  RETURN_IF_ERROR(body());
  g_removal.db.parent_dirty = true;
  g_removal.db.child_dirty = true;
  g_removal.db.child_store_row = false;
  if (Fails("phase-1")) {
    FailedCommit(before);
    return Told(AnyDatabaseError());
  }
  // Two that are durably dirty already need no sync: a power cut may then leave
  // what was known of them, which the dirty rows say not to trust.
  Committed(!(g_removal.on_disk.parent_dirty && g_removal.on_disk.child_dirty));
  g_removal.begun = g_removal.in_flight = true;
  Mutation mutation(&ctx);
  for (InodeId id : ids) mutation.ids_.emplace_back(id, 1);
  return mutation;
}
absl::StatusOr<Mutation> BeginRemove(Context &ctx, InodeId parent,
                                     std::string_view, InodeId child) {
  Check(parent == g_removal.parent && child == g_removal.child,
        "phase-1-inodes");
  Check(g_removal.transactions == 0, "phase-1-in-a-transaction");
  return BeginMutation(
      ctx, std::to_array({parent, child}),
      [&db = g_removal.db] {
        db.name = Kind::kUnknown;
        db.parent = {};
        db.child = {};
        return absl::OkStatus();
      },
      DirtyNeeds::kChanged);
}
// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ctx_ = nullptr;
}
Mutation::~Mutation() {
  if (ctx_ != nullptr) End();
}
void Mutation::End() {
  if (!ids_.empty() && IsDerivedNodeid(ids_.front().first)) {
    g_removal.number_named = false;
    ctx_ = nullptr;  // The destructor ends it no second time.
  } else if (g_removal.guards_only) {
    g_removal.guards_only = false;
    ctx_ = nullptr;  // The destructor ends it no second time.
  } else {
    g_removal.in_flight = false;
  }
  ids_.clear();
}
bool Mutation::Owns(InodeId id) const {
  if (!g_removal.in_flight) return false;
  return id == g_removal.parent ? g_removal.owns_parent : g_removal.owns_child;
}
// What a removal does to the written files: the child is one no more.
std::optional<FileDescriptor> WrittenFiles::Take(const AnswerMark &,
                                                 int64_t id) {
  Check(id == g_removal.child, "taken-from-the-written-files");
  g_removal.written = false;
  return std::nullopt;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// No such request looks for its interrupt: it is served to its end.
absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(false, "looks-for-an-interrupt");
  return absl::OkStatus();
}

// Phase 2. What the database says now is what a power cut leaves beside
// whatever the syscall did. That this may do all that the kernel's unlinkat
// does is proved (harness_unlink_step.cc).
absl::Status UnlinkAt(Context &ctx, Request &, const Mutation &mutation,
                      const Credentials &caller, InodeId parent,
                      std::string_view, int flags) {
  CheckMayRemove(mutation, caller.uid, parent);
  // The kernel has judged it by the groups that dcfs does not know.
  CapabilitySet judged;
  if (g_removal.groups_unknown && !g_removal.server_judges && caller.uid != 0) {
    judged.Add(CAP_DAC_OVERRIDE);
  }
  Check(caller.capabilities.ToKernel() == judged.ToKernel(),
        "unlink-capabilities");
  Check((flags != 0) == g_removal.is_dir, "unlink-flags");
  // (Before the call: the server may give the number to another at once.)
  Check(!g_removal.on_nfs || !g_removal.is_dir || g_removal.number_named ||
            ctx.fills.all_inflight != 0,
        "number-not-named");
  g_removal.backing.asked = true;
  const UnlinkChoice &choice = g_removal.unlink;
  g_removal.failed = g_removal.failed || choice.not_opened || choice.fails;
  if (choice.not_opened) {
    MayForget(parent);
    return FailedSyscall();
  }
  g_removal.backing.removed = !choice.fails;
  if (g_removal.backing.removed || choice.changes_though_it_fails) {
    g_removal.backing.changed = true;
    g_removal.backing.name = false;
    --g_removal.backing.links;
  }
  // A kill or a power cut now finds the syscall's work and the database as it
  // was before.
  CheckTheDatabaseIsTrue();
  if (!g_removal.backing.removed) return FailedSyscall();
  return absl::OkStatus();
}

namespace {

// A statx of `id` now. The inode number says whose it is, and the device
// whether it was read after the syscall.
struct statx StatxOf(InodeId id) {
  struct statx stx = {};
  stx.stx_ino = static_cast<uint64_t>(id);
  stx.stx_dev_minor = g_removal.backing.asked ? 1 : 0;
  stx.stx_nlink = id == g_removal.child
                      ? static_cast<uint32_t>(g_removal.backing.links)
                      : 1;
  bool counts_clients = All(id == g_removal.child, g_removal.child_suspect,
                            Either("clients-name"));
  stx.stx_nlink += static_cast<uint32_t>(counts_clients);
  return stx;
}

}  // namespace

struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef) __asm__(
    "_ZN4dcfs15ReadPhase3AttrsERNS_7ContextERNS_7RequestElN4absl12lts_"
    "2026081712optional_refIKN7bedrock14FileDescriptorEEE");
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef fd) {
  CheckMayRead();
  if (id == g_removal.child) {
    Check(fd.has_value() && (g_removal.open || g_removal.held), "statx-child");
    Check((static_cast<const void *>(&*fd) == &g_open.fd) == g_removal.open,
          "statx-other-descriptor");
  }
  RawStatx raw = {.status = Inlined(0), .value = StatxOf(id)};
  if (Fails("statx")) {
    if (!fd.has_value()) MayForget(id);
    raw.status = Inlined(AnyErrno());
  }
  return raw;
}

struct RawRemovedRead {
  uintptr_t status;
  RemovedRead value;
};
RawRemovedRead RemovedStatx(Context &, Request &, InodeId id) __asm__(
    "_ZN4dcfs16ReadRemovedAttrsERNS_7ContextERNS_7RequestEl");
RawRemovedRead RemovedStatx(Context &, Request &, InodeId id) {
  CheckMayRead();
  Check(id == g_removal.child && !g_removal.open && !g_removal.held,
        "statx-by-handle");
  RawRemovedRead raw = {.status = Inlined(0), .value = {.stx = StatxOf(id)}};
  if (Fails("stale")) {
    raw.value.stx.reset();
    raw.value.stale = true;
  }
  if (Fails("read-removed")) raw.status = Inlined(AnyErrno());
  if (!g_removal.db.child_row) raw.status = Inlined(NoRow());
  return raw;
}

// What harness_refresh_attrs.cc proves of it.
absl::Status RefreshAttrs(Context &, Request &, InodeId id,
                          struct statx *absl_nullable fetched) {
  Check(!g_removal.in_flight && g_removal.transactions == 0, "refresh-early");
  Check(id == g_removal.parent && fetched == nullptr, "refresh-inode");
  if (Fails("refresh")) {
    MayForget(id);
    return AnyErrno();
  }
  if (g_removal.db.parent_row && !g_removal.parent_suspect &&
      Either("filled")) {
    Database before = g_removal.db;
    g_removal.db.parent = {.known = true, .fresh = g_removal.backing.asked};
    MayFail(before);
  }
  return absl::OkStatus();
}

// The descriptor on the child, which only the time before the syscall can give.
absl::StatusOr<FileDescriptor> OpenNode(Context &, Request &, InodeId id, int) {
  Check(id == g_removal.child && g_removal.counted, "hold-inode");
  Check(!g_removal.renames_held && !g_removal.held, "hold-not-allowed");
  Check(!g_removal.backing.asked && g_removal.in_flight, "hold-too-late");
  if (Fails("open")) {
    g_removal.hold_refused = true;
    MayForget(id);
    return AnyErrno();
  }
  g_removal.held = true;
  return FileDescriptor();
}

// The record of a removed object, once its row is gone for good. (`void *`: the
// stubs know no RemovedFiles.)
void KeepRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id, void *absl_nonnull) __asm__(
    "_ZN4dcfs12RemovedFiles4KeepERKNS_10AnswerMarkElNS_11RemovedFileE");
void KeepRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id,
                void *absl_nonnull) {
  Check(id == g_removal.child && g_removal.held && g_removal.counted,
        "kept-not-held");
  Check(g_removal.transactions == 0 && !g_removal.db.child_row, "kept-early");
  Check(!g_removal.kept, "kept-twice");
  g_removal.kept = true;
}

// What dcfs has in memory of the child, in its two tables: the kernel's lookups
// and the open files. Their hash is not run: a find answers from the ghost.
// (Found is an iterator of absl's table as it lies in memory: the control
// byte, whose sign says full, and the slot.)
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
Found FindLookups(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlmEEJEE4findIlEENS5_8iteratorERKl");
Found FindLookups(const void *absl_nonnull, const InodeId &id) {
  if (id != g_removal.child || !g_removal.counted) return {};
  return {.control = &kFull, .slot = &g_lookups};
}
Found FindOpen(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11BackingFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindOpen(const void *absl_nonnull, const InodeId &id) {
  if (id != g_removal.child || !g_removal.open) return {};
  return {.control = &kFull, .slot = &g_open};
}

// NOLINTEND(misc-use-internal-linkage)

absl::Status SetNegative(Context &, InodeId parent, std::string_view) {
  CheckMayRun();
  Check(parent == g_removal.parent && g_removal.owns_parent, "name-not-owned");
  if (Fails("set-negative")) return FailedStatement();
  if (!g_removal.db.parent_row) return NoRow();
  g_removal.db.name = Kind::kNegative;
  return absl::OkStatus();
}

bool MayStoreUnseen(const Context &, InodeId id, mode_t) {
  return id == g_removal.child ? MayBeStoredTo() : g_removal.parent_suspect;
}

bool StatxTimesAreTimes(const struct statx &) { return Either("times"); }

absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayRun();
  Check(stx.stx_ino == static_cast<uint64_t>(id), "attributes-of-another");
  Check(id == g_removal.parent ? g_removal.owns_parent : g_removal.owns_child,
        "attributes-not-owned");
  if (Fails("update")) return FailedStatement();
  CachedAttrs now = {.known = !Fails("bad-times"),
                     .fresh = stx.stx_dev_minor == 1};
  if (id == g_removal.parent) {
    if (!g_removal.db.parent_row) return NoRow();
    g_removal.db.parent = now;
    return absl::OkStatus();
  }
  if (!g_removal.db.child_row) return NoRow();
  g_removal.db.child = now;
  if (now.known) g_removal.db.child_links = stx.stx_nlink;
  return absl::OkStatus();
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  CheckMayRun();
  if (Fails("mark")) return FailedStatement();
  if (id == g_removal.parent ? !g_removal.db.parent_row
                             : !g_removal.db.child_row) {
    return NoRow();
  }
  (id == g_removal.parent ? g_removal.db.parent : g_removal.db.child).known =
      false;
  return absl::OkStatus();
}

absl::Status CountLinkOff(Context &, InodeId id) {
  CheckMayRun();
  Check(id == g_removal.child, "count-inode");
  if (Fails("count-off")) return FailedStatement();
  // No row: a statement that changes none, and no error.
  if (g_removal.db.child_row && g_removal.db.child_links > 0) {
    --g_removal.db.child_links;
  }
  return absl::OkStatus();
}

absl::Status DeleteInode(Context &, InodeId id,
                         absl::FunctionRef<void()> deleted) {
  CheckMayRun();
  Check(id == g_removal.child, "delete-inode");
  if (Fails("delete")) return FailedStatement();
  if (!g_removal.db.child_row) return NoRow();
  DeleteChildRow(g_removal.db);
  deleted();
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  if (Fails("caller")) return Told(AnyErrno());
  return Credentials{.uid = g_removal.caller,
                     .gid = 0,
                     .groups = {},
                     .groups_unknown = g_removal.groups_unknown,
                     .capabilities = {}};
}

// What the reply says is so when it is sent.
absl::Status FuseRequest::ReplyErrno(int errnum) {
  Check(!g_removal.replied, "a-second-reply");
  Check(!g_removal.in_flight && g_removal.transactions == 0, "reply-too-early");
  Check(errnum != ENOENT || !g_removal.backing.name, "absent-but-exists");
  g_removal.replied = true;
  g_removal.errnum = errnum;
  if (Either("reply")) return AnyErrno();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
