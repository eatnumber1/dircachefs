// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of a rename (harness_rename.cc), of a link
// (harness_link.cc) and of the making of an object (harness_make.cc), over two
// names (names_ghost.h). Each stub is the contract of the function it is linked
// over: any answer that it may give, failures included, and its change of the
// ghost.
//
// An NFS client may only rename a file that is open where its name is taken
// (.nfsXXXX), and count its link still: here a name taken is a link less.

#include <asm-generic/errno.h>
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/fs.h>  // IWYU pragma: keep (RENAME_EXCHANGE)
#include <linux/stat.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/rename_plan.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

Names g_names;

using Kind = LookupResult::Kind;
using FdRef = absl::optional_ref<const FileDescriptor>;
using Statements = absl::FunctionRef<absl::Status()>;

namespace {

// Whether the request is of this object, which is known in each run: of the
// others there is nothing to say.
bool IsConcerned(size_t at) {
  if (at == kNewDirectory) {
    return !g_names.one_name && g_names.directory[1] == kNewDirectory;
  }
  if (at == kSource) return !g_names.one_name;
  if (at == kDestination) return !g_names.one_object;
  return true;
}

// Whether the request makes it, so that the database has nothing of it yet.
bool IsNew(size_t at) { return g_names.makes_an_object && at == kDestination; }

}  // namespace

ObjectState ObjectIn(size_t at, const NamesDatabase &db) {
  const Object &object = g_names.objects[at];
  const Row &row = db.rows[at];
  const DirtyMark &dirty = db.dirty_rows[at];
  // (Not a new object, of which phase 1 could know nothing.)
  bool in_flight = All(g_names.in_flight, object.dirty, !IsNew(at));
  return {
      .on_nfs = g_names.on_nfs,
      .is_dir = object.is_dir,
      .links = object.links,
      .change_unsynced = Any(object.change_unsynced, object.changed, row.born),
      .store_unsynced = object.store_unsynced,
      .in_flight = in_flight,
      .about_to_change = All(in_flight, !g_names.asked),
      .open = object.open,
      .written = object.written,
      .unseen = object.unseen,
      .unrecorded = object.unrecorded,
      .to_be_deleted = object.to_be_deleted,
      .row = row.present,
      .known = All(row.present, row.known),
      .current = Any(row.fresh, !object.changed),
      .row_links = row.links,
      .dirty = dirty.dirty,
      .store_row = dirty.store_row,
      .held = All(row.present, row.held),
      .held_written = All(row.present, row.held_written)};
}
NameState NameIn(size_t name, const NamesDatabase &db) {
  const Dentry &dentry = db.dentries[name];
  size_t directory = g_names.directory[name];
  return {.there = g_names.holds[name] != 0,
          .same_object = g_names.holds[name] == dentry.id,
          .directory_row = db.rows[directory].present,
          .directory_dirty = db.dirty_rows[directory].dirty,
          .about_to_change = All(g_names.in_flight, !g_names.asked),
          .says = dentry.kind};
}

namespace {

void EachClauseOfTheDatabase(ClauseSink says) {
  for (size_t at = 0; at < kObjects; ++at) {
    if (IsConcerned(at)) EachClause(ObjectIn(at, g_names.db), says);
  }
  for (size_t name = 0; name < (g_names.one_name ? 1 : kNames); ++name) {
    EachClause(NameIn(name, g_names.db), says);
  }
}
void EachClauseAfterAPowerCut(ClauseSink says) {
  for (size_t at = 0; at < kObjects; ++at) {
    if (IsConcerned(at)) EachClauseOnDisk(ObjectIn(at, g_names.on_disk), says);
  }
  for (size_t name = 0; name < (g_names.one_name ? 1 : kNames); ++name) {
    EachClauseOnDisk(NameIn(name, g_names.on_disk), says);
  }
}

// (`name` is a whole literal.)
void CheckClause(bool holds, std::string_view name) {
  Check(holds, name.data());
}

}  // namespace

void Committed(bool durable) {
  if (!durable && !Either("reaches-the-disk")) return;
  g_names.on_disk = g_names.db;
  g_names.disk_has_a_failed_one = false;
}
void FailedCommit(const NamesDatabase &before) {
  if (g_names.keeps_failed_commits && Either("fails-but-reaches-the-disk")) {
    g_names.on_disk = g_names.db;
    g_names.disk_has_a_failed_one = true;
  }
  g_names.db = before;
}

namespace {

void AnyFlags(Row &row, DirtyMark &dirty) {
  dirty.dirty = Either("row-dirty");
  dirty.store_row = !dirty.dirty && Either("store-row");
  row.held = Either("row-held");
  row.held_written = Either("row-held-written");
}
void AnyOnDisk(size_t at) {
  Row &row = g_names.on_disk.rows[at];
  row.present = Either("on-disk");
  row.known = Either("known-on-disk");
  row.links = Any32("links-on-disk");
  AnyFlags(row, g_names.on_disk.dirty_rows[at]);
}
void AnyOnDiskOfTheName(size_t name) {
  Dentry &dentry = g_names.on_disk.dentries[name];
  if (Either("absent-on-disk")) dentry.kind = Kind::kNegative;
  if (Either("found-on-disk")) {
    dentry = {.kind = Kind::kFound,
              .id = Either("another-on-disk") ? kUnseen : g_names.holds[name]};
  }
}

}  // namespace

void AnyRest() {
  for (size_t at = 0; at < kObjects; ++at) {
    if (!IsConcerned(at)) continue;
    if (IsNew(at)) {
      g_names.on_disk.rows[at] = g_names.db.rows[at];
      continue;
    }
    g_names.objects[at].change_unsynced = Either("change-unsynced");
    g_names.objects[at].store_unsynced = Either("store-unsynced");
    AnyFlags(g_names.db.rows[at], g_names.db.dirty_rows[at]);
    AnyOnDisk(at);
  }
  for (size_t name = 0; name < (g_names.one_name ? 1 : kNames); ++name) {
    AnyOnDiskOfTheName(name);
  }
  AllClauses all;
  EachClauseOfTheDatabase(all);
  EachClauseAfterAPowerCut(all);
  Assume(all.hold());
}

void CheckTheNamesAreTrue() {
  if (g_names.checks_the_invariant) {
    EachClauseOfTheDatabase(CheckClause);
    EachClauseAfterAPowerCut(CheckClause);
  }
  for (size_t at = 0; at < kObjects; ++at) {
    const Object &object = g_names.objects[at];
    const Row &row = g_names.db.rows[at];
    Check(Any(!row.present, !row.known, !row.overlapped),
          "known-though-overlapped");
    // (No proof has a mistake that shows this one: the stubs would make it.)
    bool read_before = All(object.known_though_late, !row.fresh);
    Check(Any(!row.present, !row.known, !object.suspect, read_before),
          "known-but-suspect");
    bool there = Any(row.present, object.forgotten);
    Check(Any(there, !object.open), "row-deleted-of-an-open-file");
    Check(Any(there, object.links == 0), "row-deleted-of-a-live-one");
  }
}

absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

bool Fails(const void *absl_nonnull name) {
  bool fails = Either(name);
  g_names.failed = g_names.failed || fails;
  return fails;
}

absl::Status FailedStatement() {
  if (Either("ends-the-transaction")) g_names.ended = true;
  return AnyDatabaseError();
}

namespace {

// Whether the request can end without a change of any name.
bool MayStillEnd() {
  if (g_names.unnamed) return !g_names.undoing;
  return !g_names.in_flight && !g_names.asked;
}

// It ends here, or goes on to what may end it otherwise.
void TellsUnlessItGoesOn(int error) {
  if (MayStillEnd()) g_names.error = error;
}

}  // namespace

absl::Status Told(absl::Status failed) {
  TellsUnlessItGoesOn(StatusToErrno(failed));
  return failed;
}
absl::Status RefusedSyscall() {
  if (g_names.first_errno != 0) {
    g_names.error = std::exchange(g_names.first_errno, 0);
    return ErrnoToStatus(g_names.error, "");
  }
  absl::Status failed = AnyErrno();
  g_names.error = StatusToErrno(failed);
  return failed;
}
absl::Status ToldOfTheUnnamed(absl::Status failed) {
  return g_names.unnamed ? Told(std::move(failed)) : failed;
}

void CheckMayRun() { Check(!g_names.ended, "statement-after-the-end"); }

namespace {

// The place of an object that the harness has.
size_t Place(InodeId id) {
  size_t at = PlaceOf(id);
  Check(at < kObjects, "other-inode");
  return at;
}

// The answer of `body` for the object `id` and its row, at a place that crux
// knows: phase 3's reads give an id that depends on which of them failed, and
// of a write to a place that it does not know, crux stops.
template <typename Body>
bool ForObject(InodeId id, Body body) {
  bool found = false;
  bool answer = false;
  for (size_t at = 0; at < kObjects; ++at) {
    if (kIds[at] != id) continue;
    found = true;
    answer = body(g_names.objects[at], g_names.db.rows[at]);
  }
  Check(found, "other-inode");
  return answer;
}

// If `goes`, a row goes, and what the database knows by it. Without a branch:
// one for each directory takes crux several times as long.
void MayDropRow(size_t at, bool goes) {
  Row &row = g_names.db.rows[at];
  row.present = All(row.present, !goes);
  for (size_t name = 0; name < kNames; ++name) {
    Dentry &dentry = g_names.db.dentries[name];
    bool by_it =
        All(goes, Any(g_names.directory[name] == at,
                      All(dentry.kind == Kind::kFound, dentry.id == kIds[at])));
    dentry.kind = by_it ? Dentry{}.kind : dentry.kind;
    dentry.id = by_it ? Dentry{}.id : dentry.id;
  }
}
void DropRow(size_t at) { MayDropRow(at, true); }
// ... unless `fails`: then dcfs knows of nothing that went.
void MayBeForgottenNow(size_t at, bool forgotten, bool fails) {
  Object &object = g_names.objects[at];
  object.forgotten = Any(object.forgotten, All(forgotten, !fails));
  MayDropRow(at, forgotten);
}

}  // namespace

namespace {

// Whether an open that fails may find the directory at `at` gone.
bool MayBeGone(size_t at, DirectoriesThen directories) {
  if (directories == DirectoriesThen::kStay) return false;
  if (directories == DirectoriesThen::kOnlyTheMovedIsGone && at != kSource) {
    return false;
  }
  return g_names.objects[at].is_dir;
}

// Whether the directory at `at` is the parent that is gone: with one of both
// names it is known which. (With an Either and the Assume in MayForget instead,
// crux takes over 20 minutes for a directory that is moved.)
bool IsTheParentThatGoes(size_t at, DirectoriesThen directories) {
  return directories == DirectoriesThen::kAParentIsGone &&
         at == g_names.directory[0] && at == g_names.directory[1];
}

}  // namespace

void MayForget(InodeId id, DirectoriesThen directories) {
  Check(g_names.transactions == 0, "forgotten-in-a-transaction");
  size_t gone = Place(id);
  NamesDatabase before = g_names.db;
  // (To dcfs it is then as if all had stayed, so the runs in which one goes
  // need no such failure. What went on the disk may be any of them. The real
  // one commits each row's end by itself, so that some may be gone for dcfs,
  // and one more on the disk alone. No clause can break by that which holds for
  // all or none: a row that is gone from the disk claims nothing.)
  bool may_fail = directories == DirectoriesThen::kStay ||
                  directories == DirectoriesThen::kAny;
  bool fails =
      g_names.keeps_failed_commits && may_fail && Either("forget-fails");
  if (Either("undecided")) g_names.db.rows[gone].known = false;
  for (size_t at = 0; at < kObjects; ++at) {
    if (IsTheParentThatGoes(at, directories)) {
      Check(g_names.db.rows[at].present, "parent-gone-before");
      MayBeForgottenNow(at, true, fails);
      continue;
    }
    bool may = Any(at == gone, MayBeGone(at, directories),
                   All(fails, g_names.objects[at].is_dir));
    MayBeForgottenNow(at, All(may, Either("forgotten")), fails);
  }
  bool parent_gone = Any(!g_names.db.rows[kOldDirectory].present,
                         !g_names.db.rows[kNewDirectory].present);
  Assume(Any(directories != DirectoriesThen::kAParentIsGone, parent_gone));
  Assume(Any(directories != DirectoriesThen::kOnlyTheMovedIsGone,
             !g_names.db.rows[kSource].present));
  if (fails) {
    FailedCommit(before);
  } else {
    Committed(Either("forgotten-durably"));
  }
  CheckTheNamesAreTrue();
}

namespace {

// Which name (`parent`, `text`) is: the old one is "a", the new one "b".
size_t NameOf(InodeId parent, std::string_view text) {
  Check(text.size() == 1 && (text[0] == 'a' || text[0] == 'b'), "other-name");
  size_t name = text[0] == 'a' ? 0 : 1;
  Check(parent == kIds[g_names.directory[name]], "other-directory");
  return name;
}

// Before each read of the backing filesystem in phase 3.
void CheckMayRead() {
  Check(g_names.in_flight, "statx-after-the-mutation");
  Check(g_names.transactions == 0, "statx-in-a-transaction");
}

// The replaced object's slots in dcfs's tables: its id, then the kernel's
// lookups of it, or its BackingFile, which begins with its FileDescriptor, a
// number (the rest zero: no registration, no writer). Enough: the find's caller
// reads no field past the last of it.
constexpr size_t kRestOfBackingFile = 124;
struct {
  InodeId id = kIds[kDestination];
  uint64_t count = 1;
} g_lookups;
struct {
  InodeId id = kIds[kDestination];
  int fd = -1;
  char rest[kRestOfBackingFile] = {};
} g_open;
constexpr signed char kFull = 1;

}  // namespace

void CheckIsOpen(InodeId id, const FileDescriptor &fd) {
  Check(g_names.objects[Place(id)].open &&
            static_cast<const void *>(&fd) == &g_open.fd,
        "read-other-descriptor");
}

namespace {
class Unwritten final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec>) override {
    Check(false, "written");
    return absl::OkStatus();
  }
};

}  // namespace
ReplySink &NoSink() {
  static absl::NoDestructor<Unwritten> sink;
  return *sink;
}

absl::Status NamesKernel::DropAttributes(uint64_t ino) {
  // Dropped before what follows is recorded, the kernel could be given the old
  // attributes again; after a failure nothing is.
  Check(g_names.asked && g_names.transactions == 0, "drop-early");
  // On NFS they are dropped also when a name of the client's is suspected,
  // which does not stand for the drop that is due later.
  if (g_names.on_nfs && g_names.in_flight && g_names.done) {
    return absl::OkStatus();
  }
  Check(!g_names.in_flight || !g_names.done, "drop-early");
  g_names.objects[Place(static_cast<InodeId>(ino))].dropped = true;
  if (Either("drop")) return AnyErrno();
  return absl::OkStatus();
}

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
  if (Fails("begin")) return ToldOfTheUnnamed(AnyDatabaseError());
  NamesDatabase before = g_names.db;
  ++g_names.transactions;
  absl::Status status = body();
  --g_names.transactions;
  bool outermost = g_names.transactions == 0;
  if (g_names.ended) Check(!status.ok(), "ended-but-ok");
  if (outermost) g_names.ended = false;
  if (!status.ok()) {
    g_names.db = before;
    return ToldOfTheUnnamed(status);
  }
  if (outermost) CheckTheNamesAreTrue();
  if (Fails("commit")) {
    if (outermost) {
      FailedCommit(before);
    } else {
      g_names.db = before;
    }
    return ToldOfTheUnnamed(AnyDatabaseError());
  }
  // The new object has a row from now on, which only its end may take.
  Object &made = g_names.objects[kDestination];
  const Row &row = g_names.db.rows[kDestination];
  bool committed = outermost && row.present && row.born;
  made.forgotten = made.forgotten && !committed;
  if (outermost) Committed(durability == sqlite3::Durability::kSync);
  return absl::OkStatus();
}

bool InATransaction(const sqlite3::Connection &) __asm__(
    "_ZNK7bedrock7sqlite310Connection13InTransactionEv");
bool InATransaction(const sqlite3::Connection &) {
  return g_names.transactions > 0 && !g_names.ended;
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
  RawAttr raw;
  if (g_names.on_nfs && id == 0) {
    // (The new name of a rename holds nothing.)
    raw.status = Inlined(kNoRow);
    return raw;
  }
  size_t at = Place(id);
  const Row &row = g_names.db.rows[at];
  // Any value, the padding too: a load of the time's second half takes some.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(0);
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  std::construct_at(&raw.value.times, StatxTimeSet{});
  raw.value.valid = row.known;
  raw.value.backing_ino = static_cast<uint64_t>(id);
  if (row.without_times) std::construct_at(&raw.value.times);
  raw.value.st.st_nlink = row.links;
  raw.value.st.st_size = row.fresh ? kReadAfter : 0;
  raw.value.st.st_mode = StatxOf(id).stx_mode;
  if (!row.present) {
    raw.status = Inlined(kNoRow);
    g_names.row_unread = true;
    TellsUnlessItGoesOn(ESTALE);
  }
  // A read's failure too may end the transaction (SQLITE_IOERR, SQLITE_NOMEM:
  // sqlite3VdbeHalt, SQLite 3.53.4).
  if (Fails("getattr")) {
    absl::Status failed =
        g_names.transactions > 0 ? FailedStatement() : AnyDatabaseError();
    g_names.row_unread = true;
    raw.status = Inlined(Told(failed));
  }
  return raw;
}

absl::StatusOr<SubvolumeRow> GetSubvolume(Context &, InodeId) {
  if (Either("subvolume")) return AnyDatabaseError();
  if (Either("no-subvolume")) {
    TellsUnlessItGoesOn(ESTALE);
    return NoRow();
  }
  return SubvolumeRow{};
}

namespace {

// Whether the object of a name has a row, which it may have again: as dcfs then
// knows, unless `fails`.
bool HasARow(InodeId id, bool fails) {
  size_t at = Place(id);
  Row &row = g_names.db.rows[at];
  if (!row.present && Either("a-row-again")) {
    // (With the hold that ReinstateInode gives, and a written file from then
    // on.)
    bool unseen = g_names.objects[at].unseen;
    Object &object = g_names.objects[at];
    object.written = Any(object.written, All(unseen, !fails));
    row = {.links = g_names.objects[at].links,
           .held = unseen,
           .held_written = unseen};
    object.forgotten = All(object.forgotten, fails);
  }
  return row.present;
}

// What a read of the directory `directory` may record: each of its names as it
// is, or nothing, and of any object its links, and its attributes or that they
// are unknown. A name's object whose row had gone may have one again.
void MayRecordName(size_t name, bool fails) {
  InodeId holds = g_names.holds[name];
  if (holds != 0 && holds != kUnseen && !HasARow(holds, fails)) return;
  if (!Either("recorded")) return;
  g_names.db.dentries[name] = {
      .kind = holds == 0 ? Kind::kNegative : Kind::kFound, .id = holds};
}
void MayRecordAttributes(size_t at) {
  const Object &object = g_names.objects[at];
  Row &row = g_names.db.rows[at];
  if (!row.present || object.links == 0 || !Either("read")) return;
  row.known = !object.unseen && !object.suspect && Either("filled");
  row.fresh = g_names.asked;
  if (row.known || Either("links-alone")) row.links = object.links;
  if (row.known) row.without_times = row.overlapped = false;
}
void MayRecord(size_t directory, bool fails) {
  // Before the syscall, nothing: the harness starts with all that may be
  // recorded then, and dcfs reads none of it but whether there is a row.
  if (!g_names.asked || !g_names.db.rows[directory].present) return;
  for (size_t name = 0; name < kNames; ++name) {
    if (g_names.directory[name] == directory) MayRecordName(name, fails);
  }
  for (size_t at = 0; at < kObjects; ++at) MayRecordAttributes(at);
}

// What a lookup in the directory finds, in a commit that may fail.
void MayCommitWhatItFinds(size_t directory) {
  MayRecord(directory, /*fails=*/false);
  Committed(false);
  if (g_names.keeps_failed_commits && g_names.asked && Either("record-fails")) {
    // (More than one that failed: each says of its own object.)
    NamesDatabase before = g_names.db;
    MayRecord(directory, /*fails=*/true);
    FailedCommit(before);
  }
  CheckTheNamesAreTrue();
}

}  // namespace

// absl::StatusOr<LookupResult> as it lies in memory (RawAttr).
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): AnyLookup sets it.
struct RawLookup {
  uintptr_t status;
  LookupResult value;
};
RawLookup
AnyLookup(Context &, Request &, InodeId parent, std::string_view name) __asm__(
    "_ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__117basic"
    "_string_viewIcNS4_11char_traitsIcEEEE");
// The name is what the backing filesystem has, or an error. What it reads
// besides (the directory itself) it may record or not, before
// an error too.
RawLookup AnyLookup(Context &, Request &, InodeId parent,
                    std::string_view name) {
  size_t at = NameOf(parent, name);
  Check(!g_names.in_flight && g_names.transactions == 0, "lookup-early");
  if (!g_names.asked || g_names.lookups_record) {
    MayCommitWhatItFinds(g_names.directory[at]);
  }
  InodeId holds = g_names.holds[at];
  RawLookup raw;
  // Any value, the padding too: a request copies the whole result. An error has
  // the name's value as well, so that crux knows the id after it.
  CrucibleHavocMemory(&raw, sizeof(raw));
  raw.status = Inlined(0);
  raw.value.kind = holds == 0 ? Kind::kNegative : Kind::kFound;
  raw.value.id = holds;
  if (Either("lookup")) {
    MayForget(parent);
    raw.status = Inlined(Told(AnyErrno()));
    return raw;
  }
  if (holds == 0) {
    bool needed = at == 0 || (g_names.flags & RENAME_EXCHANGE) != 0;
    if (needed) TellsUnlessItGoesOn(ENOENT);
    g_names.found_absent = g_names.asked;
    return raw;
  }
  // A refusal before the syscall, or none, is the run's (names_ghost.h).
  bool refused = g_names.asked && Either("refused-again");
  if (!g_names.asked && g_names.ends_at_a_lookup) {
    refused = Either("refused");
    Assume(refused || (at == 0 && !g_names.one_name));
  }
  if (refused) {
    TellsUnlessItGoesOn(EXDEV);
    raw.value.kind = Kind::kRefused;
    raw.value.id = kBoundary;
  }
  return raw;
}

// Phase 1: durable before it returns, or nothing of it that dcfs knows of.
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       Statements body, DirtyNeeds,
                                       std::span<const InodeId> crossing) {
  Check(crossing.empty(), "phase-1-crosses");
  Check(g_names.transactions == 0, "phase-1-in-a-transaction");
  NamesDatabase before = g_names.db;
  absl::Status marked = body();
  if (!marked.ok()) return Told(marked);
  // Of what is durably dirty already the mark needs no sync: a power cut may
  // then leave what was known of it, which the dirty row says not to trust.
  bool all_on_disk = true;
  for (InodeId id : ids) {
    size_t at = Place(id);
    all_on_disk = all_on_disk && g_names.on_disk.dirty_rows[at].dirty;
    g_names.db.dirty_rows[at] = {.dirty = true};
  }
  if (Fails("phase-1")) {
    FailedCommit(before);
    return Told(AnyDatabaseError());
  }
  Mutation mutation(&ctx);
  for (InodeId id : ids) {
    // One that is named twice is never the mutation's own (Mutation::Owns).
    bool twice = g_names.objects[Place(id)].dirty;
    Check(!twice, "phase-1-names-one-twice");
    // Of a fault found, what follows shows nothing more, and crux needs more
    // memory for it than there is.
    Assume(!twice);
    g_names.objects[Place(id)].dirty = true;
    mutation.ids_.emplace_back(id, 1);
  }
  Committed(!all_on_disk);
  g_names.begun = g_names.in_flight = true;
  CheckTheNamesAreTrue();
  return mutation;
}

namespace {

// Phase 1 of a change of both names, or of the only one, and of the attributes
// of `ids`.
absl::StatusOr<Mutation> BeginChangeOfNames(Context &ctx,
                                            std::span<const InodeId> ids) {
  return BeginMutation(
      ctx, ids,
      [ids]() -> absl::Status {
        // A row that is not there cannot be marked.
        for (InodeId id : ids) {
          if (g_names.db.rows[Place(id)].present) continue;
          g_names.failed = true;
          return NoRow();
        }
        g_names.db.dentries = {};
        for (InodeId id : ids) g_names.db.rows[Place(id)].known = false;
        return absl::OkStatus();
      },
      DirtyNeeds::kChanged);
}

}  // namespace

absl::StatusOr<Mutation> BeginRename(Context &ctx, InodeId parent,
                                     std::string_view name, InodeId newparent,
                                     std::string_view newname,
                                     const RenamePlan &plan,
                                     std::span<const InodeId> crossing) {
  Check(crossing.empty(), "phase-1-crosses");
  Check(NameOf(parent, name) == 0 && NameOf(newparent, newname) == 1,
        "phase-1-names");
  return BeginChangeOfNames(ctx, plan.changed.Span());
}
absl::StatusOr<Mutation> BeginCreate(Context &ctx, InodeId parent,
                                     std::string_view name) {
  Check(NameOf(parent, name) == 0, "phase-1-names");
  return BeginChangeOfNames(ctx, std::to_array({parent}));
}
// The object that a link names counts one more from phase 1 on, which its row
// says before the syscall (kSqlInvalidateLinked).
absl::StatusOr<Mutation> BeginLink(Context &ctx, InodeId src, InodeId newparent,
                                   std::string_view newname,
                                   std::span<const InodeId> crossing) {
  Check(crossing.empty(), "phase-1-crosses");
  Check(NameOf(newparent, newname) == 0 && src == kIds[kDestination],
        "phase-1-names");
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginChangeOfNames(ctx, std::to_array({newparent, src})));
  ++g_names.db.rows[kDestination].links;
  return mutation;
}
// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ctx_ = nullptr;
  other.ids_.clear();
}
Mutation::~Mutation() {
  if (ctx_ != nullptr) End();
}
void Mutation::End() {
  if (!ids_.empty() && IsDerivedNodeid(ids_.front().first)) {
    g_names.number_named = false;
    ctx_ = nullptr;  // The destructor ends it no second time.
  } else if (g_names.guards_only) {
    g_names.guards_only = false;
    ctx_ = nullptr;  // The destructor ends it no second time.
  } else {
    g_names.in_flight = false;
  }
  ids_.clear();
}
bool Mutation::Owns(InodeId id) const {
  if (!g_names.in_flight) return false;
  return ForObject(id, [](const Object &object, const Row &) {
    return object.dirty && object.owned;
  });
}
// NOLINTEND(readability-convert-member-functions-to-static)

// No such request looks for its interrupt: it is served to its end.
absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(false, "looks-for-an-interrupt");
  return absl::OkStatus();
}

void Changes(size_t at) {
  Check(g_names.objects[at].dirty, "syscall-not-dirty");
  Check(!g_names.db.rows[at].known, "syscall-attributes-cached");
  Check(g_names.db.dentries[0].kind == Kind::kUnknown &&
            g_names.db.dentries[1].kind == Kind::kUnknown,
        "syscall-names-cached");
  g_names.objects[at].changed = true;
}

namespace {

// Whether a directory is opened for the syscall.
absl::Status Opened(InodeId directory, bool fails) {
  bool there = g_names.db.rows[Place(directory)].present;
  if (there && !fails) return absl::OkStatus();
  g_names.open_refused = true;
  if (!there) {
    // The row was there when the request began (RequireAttr). (dcfs tells this
    // as ENOENT, not as ESTALE: row F3270.)
    g_names.error = ENOENT;
    return NoRow();
  }
  MayForget(directory);
  return RefusedSyscall();
}

// The object at kDestination has lost a name.
void LoseALink() {
  Object &object = g_names.objects[kDestination];
  uint64_t left = g_names.on_nfs ? g_names.links_after : object.links - 1;
  object.links = object.is_dir ? 0 : left;
}

// What a rename does of two objects, or of one and nothing.
void ExchangeOrMove(unsigned flags) {
  InodeId source = g_names.holds[0];
  InodeId destination = g_names.holds[1];
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  InodeId whiteout = (flags & RENAME_WHITEOUT) != 0 ? kUnseen : 0;
  g_names.holds = {exchange ? destination : whiteout, source};
  Changes(g_names.directory[0]);
  Changes(g_names.directory[1]);
  Changes(kSource);
  if (destination == 0) return;
  Changes(kDestination);
  if (!exchange) LoseALink();
}

}  // namespace

void CheckIsUnder(const Mutation &mutation,
                  std::initializer_list<InodeId> ids) {
  if (!g_names.begun) return;
  for (InodeId id : ids) CheckNames(mutation, id);
}

// Phase 2. What the database says now is what a power cut leaves beside
// whatever the syscall did. That these two may do all that the kernel's linkat
// and renameat2 do is proved (harness_name_steps.cc).
absl::Status LinkAt(Context &, Request &, const Mutation &mutation,
                    const Credentials &, InodeId src, InodeId newparent,
                    std::string_view newname) {
  Object &linked = g_names.objects[kDestination];
  Check(NameOf(newparent, newname) == 0 && src == kIds[kDestination],
        "link-names");
  CheckIsUnder(mutation, {src, newparent});
  Check(g_names.transactions == 0 && g_names.in_flight, "link-early");
  Check(!g_names.asked, "a-second-link");
  g_names.asked = true;
  // The object is opened first, then the directory.
  bool second_fails = g_names.not_opened && Either("new-directory");
  RETURN_IF_ERROR(Opened(src, g_names.not_opened && !second_fails));
  RETURN_IF_ERROR(Opened(newparent, second_fails));
  g_names.done = !g_names.fails;
  if (g_names.done || g_names.changes_though_it_fails) {
    Assume(g_names.holds[0] == 0);
    g_names.holds[0] = src;
    Changes(g_names.directory[0]);
    Changes(kDestination);
    // What was stored to it with no link counts from now on.
    linked.store_unsynced =
        Any(linked.store_unsynced, All(linked.links == 0, linked.unseen));
    ++linked.links;
  }
  CheckTheNamesAreTrue();
  if (!g_names.done) return RefusedSyscall();
  return absl::OkStatus();
}
absl::Status RenameAt(Context &ctx, Request &, const Mutation &mutation,
                      const Credentials &, InodeId parent,
                      std::string_view name, InodeId newparent,
                      std::string_view newname, unsigned flags) {
  Check(NameOf(parent, name) == 0 && NameOf(newparent, newname) == 1,
        "rename-names");
  CheckIsUnder(mutation, {parent, newparent});
  Check(flags == g_names.flags, "rename-flags");
  Check(g_names.transactions == 0 && g_names.in_flight, "rename-early");
  Check(!g_names.asked, "a-second-rename");
  // A directory that it replaces is removed: before that, for the server may
  // give the number to another at once.
  bool removes = g_names.on_nfs && flags == 0 && g_names.holds[1] != 0 &&
                 g_names.holds[1] != g_names.holds[0] &&
                 g_names.objects[kDestination].is_dir;
  Check(!removes || g_names.number_named || ctx.fills.all_inflight != 0,
        "number-not-named");
  // An NFS client refuses each flag (fs/nfs/dir.c:nfs_rename, Linux v7.3-rc7).
  Assume(!g_names.on_nfs || flags == 0 ||
         (g_names.fails && !g_names.changes_though_it_fails));
  g_names.asked = true;
  // The new directory is opened after the old one.
  bool new_not_opened = g_names.not_opened && Either("new-directory");
  RETURN_IF_ERROR(Opened(parent, g_names.not_opened && !new_not_opened));
  RETURN_IF_ERROR(Opened(newparent, new_not_opened));
  InodeId source = g_names.holds[0];
  InodeId destination = g_names.holds[1];
  // More than the kernel lets through: RENAME_NOREPLACE where there is an
  // object, or one of another kind in its place. The code must do right by them
  // too.
  bool can =
      source != 0 && ((flags & RENAME_EXCHANGE) == 0 || destination != 0);
  g_names.done = can && !g_names.fails;
  g_names.objects[kDestination].counted_links =
      g_names.db.rows[kDestination].links;
  if (can && source != destination &&
      (g_names.done || g_names.changes_though_it_fails)) {
    ExchangeOrMove(flags);
  }
  CheckTheNamesAreTrue();
  if (!g_names.done) return RefusedSyscall();
  return absl::OkStatus();
}

struct statx StatxOf(InodeId id) {
  const Object &object = g_names.objects[Place(id)];
  struct statx stx = {};
  stx.stx_ino = static_cast<uint64_t>(id);
  stx.stx_dev_minor = g_names.asked ? 1 : 0;
  stx.stx_size = g_names.asked ? kReadAfter : 0;
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_mode = S_IFREG;
  if (object.is_dir) stx.stx_mode = S_IFDIR;
  if (object.is_symlink) stx.stx_mode = S_IFLNK;
  bool counts_clients = All(object.suspect, Either("clients-name"));
  stx.stx_nlink = static_cast<uint32_t>(object.links) +
                  static_cast<uint32_t>(counts_clients);
  if (object.no_times) stx.stx_mtime.tv_nsec = kNoTime;
  return stx;
}

struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef) __asm__(
    "_ZN4dcfs15ReadPhase3AttrsERNS_7ContextERNS_7RequestElN4absl12lts_"
    "2026081712optional_refIKN7bedrock14FileDescriptorEEE");
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef fd) {
  CheckMayRead();
  size_t at = Place(id);
  Object &object = g_names.objects[at];
  // An object that lost a name may have no other way to it than the descriptor.
  bool exchange = (g_names.flags & RENAME_EXCHANGE) != 0;
  bool lost_a_name = at == kDestination && !exchange && !g_names.gives_a_name;
  Check(fd.has_value() || !lost_a_name || (!object.open && !object.held),
        "statx-without-descriptor");
  if (fd.has_value() && !(g_names.makes_an_object && object.is_dir)) {
    Check(object.open || object.held, "statx-descriptor");
    Check((static_cast<const void *>(&*fd) == &g_open.fd) == object.open,
          "statx-other-descriptor");
  }
  RawStatx raw = {.status = Inlined(0), .value = StatxOf(id)};
  if (object.unreadable) {
    object.unread = true;
    if (!fd.has_value()) MayForget(id);
    raw.status = Inlined(AnyErrno());
  } else {
    // By its handle, one with no row fails: another run's, where it does.
    Assume(fd.has_value() || g_names.db.rows[at].present);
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
  size_t at = Place(id);
  Object &object = g_names.objects[at];
  Check(!object.open && !object.held, "statx-by-handle");
  RawRemovedRead raw = {.status = Inlined(0), .value = {.stx = StatxOf(id)}};
  if (Either("stale")) {
    raw.value.stx.reset();
    raw.value.stale = true;
    object.unread = true;
  }
  if (Either("read-removed")) {
    raw.status = Inlined(AnyErrno());
    object.unread = true;
  }
  if (!g_names.db.rows[at].present) {
    raw.status = Inlined(NoRow());
    object.unread = true;
  }
  return raw;
}

namespace {

// What a fill may record of an object that was read, or nothing, if another
// change overlaps: of one that the kernel may store to, or that has no name, or
// a time that is no time, that it is unknown (dcfs/backing.cc, WriteAttrs).
void MayFill(size_t at) {
  const Object &object = g_names.objects[at];
  Row &row = g_names.db.rows[at];
  if (!row.present || !Either("filled")) return;
  row.known = !object.unseen && !object.suspect && !object.no_times &&
              object.links != 0;
  row.fresh = g_names.asked;
  row.overlapped = false;
  if (object.no_times) return;
  row.links = object.links;
  row.without_times = false;
}
absl::Status Fill(size_t at) {
  NamesDatabase before = g_names.db;
  MayFill(at);
  if (Fails("fill")) {
    FailedCommit(before);
    return AnyErrno();
  }
  Committed(false);
  return absl::OkStatus();
}

// Any answer of a read of `id` and of its record. Whether it was read.
bool ReadAndFill(InodeId id, struct statx *absl_nullable fetched) {
  Check(!g_names.in_flight && g_names.transactions == 0, "refresh-early");
  if (Either("refresh")) return false;
  if (fetched != nullptr) *fetched = StatxOf(id);
  return true;
}

}  // namespace

// What harness_refresh_attrs.cc proves of it.
absl::Status RefreshAttrs(Context &, Request &, InodeId id,
                          struct statx *absl_nullable fetched) {
  size_t at = Place(id);
  // By its handle, one with no row is not found.
  if (!ReadAndFill(id, fetched) || !g_names.db.rows[at].present) {
    if (fetched != nullptr) *fetched = {};
    MayForget(id);
    return AnyErrno();
  }
  return Fill(at);
}
// The record alone, of what was read before.
absl::Status FillAttrsFromStatx(Context &, InodeId id, CacheFill,
                                const struct statx &) {
  Check(!g_names.in_flight && g_names.transactions == 0, "refresh-early");
  return Fill(Place(id));
}
absl::Status RefreshAttrsFromFd(Context &, Request &, InodeId id,
                                const FileDescriptor &fd,
                                struct statx *absl_nullable fetched) {
  CheckIsOpen(id, fd);
  if (!ReadAndFill(id, fetched)) return AnyErrno();
  return Fill(Place(id));
}

// Asked only with names in mountpoints=, of which the harness has none.
absl::Status LookAtSide(Context &, Request &, InodeId) {
  Check(false, "side-without-names");
  return AnyErrno();
}

// The descriptor on the child, which only the time before the syscall can give;
// or the one on the directory that an object is made in.
absl::StatusOr<FileDescriptor> OpenNode(Context &, Request &, InodeId id, int) {
  if (g_names.makes_an_object) {
    Check(id == kIds[kOldDirectory], "open-inode");
    Check(g_names.in_flight || g_names.unnamed, "open-early");
    Check(!g_names.asked, "open-too-late");
    RETURN_IF_ERROR(Opened(id, g_names.not_opened));
    return FileDescriptor();
  }
  Object &object = g_names.objects[Place(id)];
  Check(id == kIds[kDestination] && object.counted, "hold-inode");
  Check(!g_names.renames_held && !object.held, "hold-not-allowed");
  Check(!g_names.asked && g_names.in_flight, "hold-too-late");
  if (object.hold_fails) {
    object.hold_refused = true;
    MayForget(id, object.directories_then);
    return AnyErrno();
  }
  object.held = true;
  return FileDescriptor();
}

// The record of a removed object, once its row is gone for good. (`void *`: the
// stubs know no RemovedFiles.)
void KeepRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id, void *absl_nonnull) __asm__(
    "_ZN4dcfs12RemovedFiles4KeepERKNS_10AnswerMarkElNS_11RemovedFileE");
void KeepRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id,
                void *absl_nonnull) {
  Object &object = g_names.objects[Place(id)];
  Check(object.held && object.counted, "kept-not-held");
  Check(g_names.transactions == 0 && !g_names.db.rows[Place(id)].present,
        "kept-early");
  Check(!object.kept, "kept-twice");
  object.kept = true;
}

// A refused delete, kept for another try. It reads the row, and no result of it
// is here: harness_tmpfile.cc and harness_release_file.cc prove what it notes,
// with it as it is. (Here crux took from 3 to over 15 minutes for its entry in
// PendingDeletes, a table that no request here reads again. `void *`: a
// std::optional<FileDescriptor>, which the caller ends.)
void NoteRefused(void *absl_nonnull, InodeId id, void *absl_nonnull) __asm__(
    "_ZN4dcfs14PendingDeletes11NoteRefusedElNSt3__18optionalIN7bedrock14"
    "FileDescriptorEEE");
void NoteRefused(void *absl_nonnull, InodeId id, void *absl_nonnull) {
  CheckMayRun();
  Place(id);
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
  bool counted =
      g_names.objects[kDestination].counted || g_names.lookup_counted;
  if (id != kIds[kDestination] || !counted) {
    return {};
  }
  return {.control = &kFull, .slot = &g_lookups};
}
Found FindOpen(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11BackingFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindOpen(const void *absl_nonnull, const InodeId &id) {
  // (No request here asks for the file of the object that it moves, but on NFS
  // of one that has both names.)
  Check(id != kIds[kSource] || !g_names.objects[kSource].open ||
            (g_names.on_nfs && g_names.holds[1] == id),
        "other-open");
  if (id != kIds[kDestination] || !g_names.objects[kDestination].open) {
    return {};
  }
  return {.control = &kFull, .slot = &g_open};
}

// NOLINTEND(misc-use-internal-linkage)

namespace {

// What the database says of a name from now on.
absl::Status Record(InodeId parent, std::string_view text, Dentry dentry) {
  CheckMayRun();
  size_t name = NameOf(parent, text);
  size_t directory = g_names.directory[name];
  Check(g_names.objects[directory].owned, "name-not-owned");
  if (Fails("record-name")) return FailedStatement();
  if (!g_names.db.rows[directory].present) return NoRow();
  if (dentry.id != 0 && !g_names.db.rows[Place(dentry.id)].present) {
    return NoRow();
  }
  g_names.db.dentries[name] = dentry;
  return absl::OkStatus();
}

}  // namespace

absl::Status SetNegative(Context &, InodeId parent, std::string_view name) {
  return Record(parent, name, {.kind = Kind::kNegative});
}
absl::Status LinkDentry(Context &, InodeId parent, std::string_view name,
                        InodeId child) {
  return Record(parent, name, {.kind = Kind::kFound, .id = child});
}

// Asked again of the same times, it says the same.
bool StatxTimesAreTimes(const struct statx &stx) {
  return ForObject(static_cast<InodeId>(stx.stx_ino),
                   [](Object &object, const Row &) {
                     if (object.no_times) object.unread = true;
                     return !object.no_times;
                   });
}
bool MayStoreUnseen(const Context &, InodeId id, mode_t mode) {
  Check((mode & S_IFMT) == (StatxOf(id).stx_mode & S_IFMT), "unseen-mode");
  return ForObject(id, [](const Object &object, const Row &) {
    return object.unseen || object.suspect;
  });
}

absl::Status UpdateAttr(Context &, InodeId id, const struct statx &stx) {
  CheckMayRun();
  Check(stx.stx_ino == static_cast<uint64_t>(id), "attributes-of-another");
  if (Fails("update")) return FailedStatement();
  bool times = StatxTimesAreTimes(stx);
  bool present = ForObject(id, [times, &stx](const Object &object, Row &row) {
    Check(object.owned, "attributes-not-owned");
    if (!row.present) return false;
    row.known = times;
    row.fresh = stx.stx_dev_minor == 1;
    if (times) row.links = stx.stx_nlink;
    if (times) row.without_times = false;
    return true;
  });
  if (!present) return NoRow();
  return absl::OkStatus();
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  CheckMayRun();
  if (Fails("mark")) return FailedStatement();
  bool present = ForObject(id, [](const Object &, Row &row) {
    if (row.present) row.known = false;
    return row.present;
  });
  if (!present) return NoRow();
  return absl::OkStatus();
}

absl::Status CountLinkOff(Context &, InodeId id) {
  CheckMayRun();
  Check(id == kIds[kDestination], "count-inode");
  if (Fails("count-off")) return FailedStatement();
  // No row: a statement that changes none, and no error.
  Row &row = g_names.db.rows[kDestination];
  if (row.present && row.links > 0) --row.links;
  return absl::OkStatus();
}

absl::Status DeleteInode(Context &, InodeId id,
                         absl::FunctionRef<void()> deleted) {
  CheckMayRun();
  Check(id == kIds[kDestination], "delete-inode");
  if (Fails("delete")) return FailedStatement();
  if (!g_names.db.rows[kDestination].present) return NoRow();
  DropRow(kDestination);
  deleted();
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  g_names.no_caller = Either("caller");
  if (g_names.no_caller) return Told(AnyErrno());
  return Credentials{
      .uid = g_names.caller, .gid = 0, .groups = {}, .capabilities = {}};
}

// What the reply says is so when it is sent.
absl::Status FuseRequest::ReplyErrno(int errnum) {
  Check(!g_names.replied, "a-second-reply");
  Check(!g_names.in_flight && g_names.transactions == 0, "reply-too-early");
  bool exchange = (g_names.flags & RENAME_EXCHANGE) != 0;
  Check(errnum != ENOENT || g_names.holds[0] == 0 ||
            (exchange && g_names.holds[1] == 0),
        "absent-but-exists");
  g_names.replied = true;
  g_names.errnum = errnum;
  if (Either("reply")) return AnyErrno();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
