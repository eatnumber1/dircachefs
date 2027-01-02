// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What a run leaves for later ones of the names that dcfs hides on NFS
// (dcfs/hidden_name_notes.h), over the real SQLite: one change of the notes
// (the macros), while any one system call of SQLite's fails with EIO, or none.
// After OK the notes are what they were, but for what the change says, in this
// connection and in the files. What has to outlast a power loss is synced then,
// with all that was written before it. After an error, which is of a call that
// failed, no note is changed, or, where the sync is after the commit, all are
// that were to be.
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/cache.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/migrate.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// The run of the setup is on the boot of the last start.
constexpr std::string_view kThisBoot = *kLastStart.boot;
constexpr std::string_view kAnotherBoot =
    "fedcba98-7654-3210-fedc-ba9876543210";

// Chosen: the number of a connection, not the default.
constexpr uint32_t kConnection = 7;
// Chosen: another one.
constexpr uint32_t kAnotherConnection = 8;

// Chosen: the byte of each handle, none of them another's.
enum class Handle : uint8_t {
  kDirectory = 1,
  kAnotherDirectory = 2,
  kFoundLate = 3,
  kChangedLate = 4,
  kNewLate = 5,
};

FileHandle HandleOf(Handle handle) {
  return {.handle_type = 1, .bytes = {static_cast<uint8_t>(handle)}};
}

// Chosen: any bytes, each another.
constexpr HiddenNameKey kKey = {
    .bytes = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}};
#ifdef FIRST_KEY
// Chosen: another key than kKey.
constexpr HiddenNameKey kAnotherKey = {.bytes = {17}};
#endif

// What the notes say.
struct Notes {
  std::optional<HiddenNameKey> key = kKey;
  std::vector<NotedDirectory> directories;
  std::optional<TakenName> taken;
  std::vector<LateObject> late;
  std::optional<std::string> missed;
};

NotedDirectory NotedIn(Handle directory, std::string_view boot,
                       uint32_t connection) {
  return {.directory = HandleOf(directory),
          .boot_id = std::string(boot),
          .connection = connection};
}

// (Each name fills a string that has its bytes in itself: kWorldRows says why.)
TakenName Taken() {
  return {.directory = HandleOf(Handle::kDirectory),
          .name = "a-name-of-twenty-two-b",
          .hidden_name = "its-hidden-name-of-22b"};
}

// Chosen: numbers of inodes, in the order in which the notes are listed.
enum class Ino : uint8_t { kFoundLate = 11, kChangedLate = 12, kNewLate = 13 };

LateObject LateOf(Handle handle, Ino ino, bool changed) {
  return {.object = HandleOf(handle),
          .ino = static_cast<uint64_t>(ino),
          .changed = changed};
}
LateObject FoundLate() {
  return LateOf(Handle::kFoundLate, Ino::kFoundLate, /*changed=*/false);
}
LateObject ChangedLate() {
  return LateOf(Handle::kChangedLate, Ino::kChangedLate, /*changed=*/true);
}

// What the setup leaves.
Notes Left() {
  Notes notes;
#ifdef FIRST_KEY
  notes.key.reset();
#endif
  notes.directories = {
      NotedIn(Handle::kDirectory, kThisBoot, kConnection),
      NotedIn(Handle::kAnotherDirectory, kThisBoot, kConnection),
      NotedIn(Handle::kDirectory, kAnotherBoot, kAnotherConnection)};
#ifdef HAS_TAKEN
  notes.taken = Taken();
#endif
  notes.late = {FoundLate(), ChangedLate()};
#ifdef MISSED_ON
  notes.missed = MISSED_ON;
#endif
  return notes;
}

constexpr std::string_view kSqlMissed =
    "SELECT missed_boot_id FROM cache_state WHERE id = 1";

// Two connections' notes, as cache_world.cc's.
constinit HiddenNameNotes *absl_nullable g_notes = nullptr;
constinit HiddenNameNotes *absl_nullable g_reader = nullptr;

absl::StatusOr<std::optional<std::string>> MissedIn(sqlite3::Connection &db) {
  absl::StatusOr<sqlite3::Statement *> prepared = db.Prepared(kSqlMissed);
  if (!prepared.ok()) return prepared.status();
  sqlite3::Statement &read = **prepared;
  absl::StatusOr<bool> found = read.Step();
  Check(found.ok() && *found, "the-row-of-the-state");
  auto missed = read.Column<std::optional<std::string>>(0);
  Check(read.Reset().ok(), "the-end-of-a-read");
  return missed;
}

// Whether a run finds `key` in `db`, or none, for which it would make one.
bool KeyIs(Cache &cache, std::optional<HiddenNameKey> key) {
  AssertMayWaitForDisk();
  absl::StatusOr<HiddenNameNotes> found =
      HiddenNameNotes::Open(cache, []() -> absl::StatusOr<HiddenNameKey> {
        return FailedPreconditionErrorBuilder();
      });
  if (!key.has_value()) return absl::IsFailedPrecondition(found.status());
  return found.ok() && found->key().bytes == key->bytes;
}

bool Say(Context &ctx, HiddenNameNotes &notes, const Notes &what) {
  AssertMayWaitForDisk();
  absl::StatusOr<std::vector<NotedDirectory>> directories = notes.Directories();
  absl::StatusOr<std::optional<TakenName>> taken = notes.Taken();
  absl::StatusOr<std::vector<LateObject>> late = notes.Late();
  absl::StatusOr<std::optional<std::string>> missed = MissedIn(ctx.db);
  return KeyIs(ctx.cache, what.key) && directories.ok() && taken.ok() &&
         late.ok() && missed.ok() && *directories == what.directories &&
         *taken == what.taken && *late == what.late && *missed == what.missed;
}

// In this connection, and in another one, which reads the files.
bool AllSay(const Notes &what) {
  return Say(World(), *g_notes, what) && Say(Reader(), *g_reader, what);
}

HiddenNameNotes *absl_nonnull Opened(Cache &cache) {
  AssertMayWaitForDisk();
  absl::StatusOr<HiddenNameNotes> opened =
      HiddenNameNotes::Open(cache, [] { return kKey; });
  Check(opened.ok() && opened->key().bytes == kKey.bytes, "setup: notes");
  return new HiddenNameNotes(*std::move(opened));
}

}  // namespace

// It makes each change once and undoes it, so that all is prepared.
void EndOfSetup() {
  AssertMayWaitForDisk();
  g_notes = Opened(World().cache);
  g_reader = Opened(Reader().cache);
  HiddenNameNotes &notes = *g_notes;
  constexpr auto kNotSynced = sqlite3::Durability::kNormal;
  Check(notes.BeginRun(kThisBoot).ok(), "setup: a run");
  Check(notes.Note(NotedIn(Handle::kDirectory, kThisBoot, kConnection),
                   kNotSynced)
                .ok() &&
            notes.Forget(HandleOf(Handle::kDirectory)).ok(),
        "setup: a note less");
  Check(notes.Take(Taken()).ok() && notes.GiveBack().ok(), "setup: a name");
  Notes left = Left();
  for (const NotedDirectory &noted : left.directories) {
    Check(notes.Note(noted, kNotSynced).ok(), "setup: a note");
  }
  Check(HiddenNameNotes::NoteLate(World().db, left.late, kThisBoot).ok(),
        "setup: late objects");
#ifdef HAS_TAKEN
  Check(notes.Take(Taken()).ok(), "setup: a taken name");
#endif
#ifdef MISSED_ON
  Check(World()
            .db
            .Exec("UPDATE cache_state SET missed_boot_id = '" MISSED_ON
                  "' WHERE id = 1")
            .ok(),
        "setup: missed removals");
#endif
#ifdef NO_LAST_BOOT
  Check(ForgetLastStart(World()).ok(), "setup: no last boot");
#endif
#ifdef FIRST_KEY
  Check(World().db.Exec("DELETE FROM hidden_name_key").ok(), "setup: no key");
#endif
  Check(AllSay(left), "setup: what is left");
}

namespace {

// Change: the call, which makes `notes` what they are to say after it. Whether
// it answers what it should is `right`.
// kSyncs: whether its OK says that all is synced. kCommitsFirst: whether it
// syncs after its commit, which stays if the sync fails.
#ifdef NOTE
constexpr bool kSyncs = false;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  NotedDirectory noted =
      NotedIn(Handle::kAnotherDirectory, kThisBoot, kAnotherConnection);
  notes.directories.push_back(noted);
  return g_notes->Note(noted, sqlite3::Durability::kNormal);
}
#elif defined(NOTE_SYNCED)
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = true;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  NotedDirectory noted =
      NotedIn(Handle::kAnotherDirectory, kAnotherBoot, kConnection);
  notes.directories.push_back(noted);
  return g_notes->Note(noted, sqlite3::Durability::kSync);
}
#elif defined(NOTE_AGAIN)
// It is there, but may not be synced.
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  return g_notes->Note(notes.directories.front(), sqlite3::Durability::kSync);
}
#elif defined(FORGET)
constexpr bool kSyncs = false;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  notes.directories = {notes.directories[1]};
  return g_notes->Forget(HandleOf(Handle::kDirectory));
}
#elif defined(TAKE)
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  notes.taken = Taken();
  return g_notes->Take(*notes.taken);
}
#elif defined(TAKE_A_SECOND)
constexpr bool kSyncs = false;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &, bool &right) {
  AssertMayWaitForDisk();
  TakenName second = Taken();
  second.directory = HandleOf(Handle::kAnotherDirectory);
  absl::Status taken = g_notes->Take(second);
  right = !taken.ok();
  return absl::IsFailedPrecondition(taken) ? absl::OkStatus() : taken;
}
#elif defined(GIVE_BACK)
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  AssertMayWaitForDisk();
  notes.taken.reset();
  return g_notes->GiveBack();
}
#elif defined(NOTE_LATE)
// One that was only found is of a change now, one of a change is found, and a
// third is new.
constexpr bool kSyncs = false;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &) {
  LateObject now_changed = FoundLate();
  now_changed.changed = true;
  LateObject now_found = ChangedLate();
  now_found.changed = false;
  LateObject fresh = LateOf(Handle::kNewLate, Ino::kNewLate, /*changed=*/false);
  notes.late = {now_changed, ChangedLate(), fresh};
  return HiddenNameNotes::NoteLate(
      World().db, std::array{now_changed, now_found, fresh}, kThisBoot);
}
#elif defined(BEGIN_RUN)
// On BOOT. ON_THIS_BOOT and CACHE_MISSED are what it is to answer.
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = true;
std::optional<std::string> MissedAfter(std::string_view boot, bool missed) {
  if (!missed) return std::nullopt;
  return std::string(boot);
}
// The server has done all, or never will, once the client has booted.
std::vector<LateObject> LateAfter(std::string_view boot,
                                  std::vector<LateObject> late) {
  if (boot != kThisBoot) late.clear();
  return late;
}
absl::Status Change(Notes &notes, bool &right) {
  AssertMayWaitForDisk();
  notes.missed = MissedAfter(BOOT, CACHE_MISSED);
  notes.late = LateAfter(BOOT, std::move(notes.late));
  absl::StatusOr<HiddenNameNotes::Before> before = g_notes->BeginRun(BOOT);
  if (!before.ok()) return before.status();
  right =
      *before == HiddenNameNotes::Before{.on_this_boot = ON_THIS_BOOT,
                                         .cache_missed_removals = CACHE_MISSED};
  return absl::OkStatus();
}
#elif defined(FIRST_KEY)
constexpr bool kSyncs = true;
constexpr bool kCommitsFirst = false;
absl::Status Change(Notes &notes, bool &right) {
  AssertMayWaitForDisk();
  notes.key = kAnotherKey;
  absl::StatusOr<HiddenNameNotes> opened =
      HiddenNameNotes::Open(World().cache, [] { return kAnotherKey; });
  if (!opened.ok()) return opened.status();
  right = opened->key().bytes == kAnotherKey.bytes;
  return absl::OkStatus();
}
#endif

// A change before it, by this process, which nothing synced: of a row that no
// note has.
void ChangeUnsynced() {
  Check(ForgetSourceIdMap(World().db).ok(), "the-change-before");
}

// Not covered: what harness_get_row.cc does not; a note that holds what dcfs
// never writes; handles, names and boots of another length; how much of a
// commit a power loss leaves (harness_power_loss.cc); and the one failure that
// os_ghost.h names (mark_kept_locked).
void Prove() {
  Notes before = Left();
  Notes after = before;
  bool right = true;
  g_os.armed = true;
  ChangeUnsynced();
  g_os.fail_at = CrucibleInt64("the call that fails");
  absl::Status changed = Change(after, right);
  g_os.armed = false;
  // The change before moves a read mark.
  CrucibleAssume(g_os.mark_kept_locked ? 0 : 1,
                 "not that a read mark stays locked", 0);
  if (!changed.ok()) {
    Check(g_os.failed && !absl::IsNotFound(changed),
          "an-error-with-no-failure");
    Check(AllSay(before) || (kCommitsFirst && AllSay(after)),
          "half-of-a-change");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(!kSyncs || AllSynced(), "ok-before-the-sync");
  Check(right, "the-answer");
  Check(AllSay(after), "the-notes");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
