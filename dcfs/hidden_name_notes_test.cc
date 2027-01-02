// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_name_notes.h"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/globals.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/cache.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/migrate.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using sqlite3::Durability;
using ::testing::_;
using ::testing::AtLeast;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr HiddenNameKey kKey = {
    .bytes = {1, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 255}};
constexpr std::string_view kBoot = "0d1f";
constexpr std::string_view kNextBoot = "0d1f-2";

// A type below zero, and a zero and a byte that is no text among the bytes.
constexpr std::array<uint8_t, 4> kHandleBytes = {0, 10, 32, 255};
constexpr uint32_t kConnection = 0xffff'ffff;

FileHandle Handle() {
  return {.handle_type = -1,
          .bytes = {kHandleBytes.begin(), kHandleBytes.end()}};
}
NotedDirectory Noted() {
  return {.directory = Handle(),
          .boot_id = std::string(kBoot),
          .connection = kConnection};
}
LateObject Late() { return {.object = Handle(), .ino = 1, .changed = true}; }
TakenName Name() {
  return {.directory = Handle(), .name = "\xff\nb", .hidden_name = ".hidden"};
}

class HiddenNameNotesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(testing::TempDir(), "notes_"));
    path_ = absl::StrCat(dir, "/x.db");
  }

  // Of the cache at `path_`, which is made if it is not there.
  absl::StatusOr<sqlite3::Connection *> Connect() {
    ASSIGN_OR_RETURN(sqlite3::Connection db,
                     sqlite3::ConnectionFactory{.path = path_}.Open());
    RETURN_IF_ERROR(Migrate(db, RootIdentity()));
    return &connections_.emplace_back(std::move(db));
  }

  absl::StatusOr<HiddenNameNotes> OpenIn(sqlite3::Connection &db)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return HiddenNameNotes::Open(caches_.emplace_back(db),
                                 [this]() -> absl::StatusOr<HiddenNameKey> {
                                   ++keys_made_;
                                   return kKey;
                                 });
  }
  // Called again while the last one is open, a later run after a kill.
  absl::StatusOr<HiddenNameNotes> Open()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    ASSIGN_OR_RETURN(sqlite3::Connection * db, Connect());
    return OpenIn(*db);
  }

  std::string path_;
  int keys_made_ = 0;
  // Which stay where they are.
  std::deque<sqlite3::Connection> connections_;
  std::deque<Cache> caches_;
};

TEST_F(HiddenNameNotesTest, TheKeyIsMadeOnce) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes first, Open());
  EXPECT_EQ(first.key().bytes, kKey.bytes);
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes second, Open());
  EXPECT_EQ(second.key().bytes, kKey.bytes);
  EXPECT_EQ(keys_made_, 1);
}

TEST_F(HiddenNameNotesTest, WithNoKeyThereAreNoNotes) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  auto no_key = []() -> absl::StatusOr<HiddenNameKey> {
    return AbortedErrorBuilder() << "no numbers";
  };
  EXPECT_THAT(HiddenNameNotes::Open(caches_.emplace_back(*db), no_key),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(Open(), IsOk());
  EXPECT_EQ(keys_made_, 1);
}

// Not even by who logs each statement with its values.
TEST_F(HiddenNameNotesTest, TheKeyIsNotLogged) {
  AssertMayWaitForDisk();
  constexpr int kEachStatement = 3;
  int before = absl::SetVLogLevel("sqlite", kEachStatement);
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(_, _, HasSubstr("INSERT INTO hidden_name_key")))
      .Times(AtLeast(1));
  EXPECT_CALL(log, Log(_, _, HasSubstr("0100030405"))).Times(0);
  log.StartCapturingLogs();
  EXPECT_THAT(Open(), IsOk());
  EXPECT_THAT(Open(), IsOk());
  log.StopCapturingLogs();
  absl::SetVLogLevel("sqlite", before);
}

TEST_F(HiddenNameNotesTest, AKeyOfAnotherSizeIsRefusedAndNotQuoted) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  ASSERT_THAT(db->Exec("INSERT INTO hidden_name_key (id, key) "
                       "VALUES (1, x'414243')"),
              IsOk());
  absl::Status opened = OpenIn(*db).status();
  EXPECT_THAT(opened, StatusIs(absl::StatusCode::kInvalidArgument,
                               HasSubstr("3 bytes")));
  EXPECT_THAT(opened.ToString(), Not(HasSubstr("ABC")));
  EXPECT_EQ(keys_made_, 0);
}

TEST_F(HiddenNameNotesTest, NoRunBeginsWithoutTheCachesRow) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes notes, OpenIn(*db));
  ASSERT_THAT(db->Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(notes.BeginRun(kBoot),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// Whether this boot had a run, and whether the cache was there for it: one that
// was not has to doubt what it reads until the next boot.
TEST_F(HiddenNameNotesTest, SaysWhetherThisBootHadARunThatTheCacheMissed) {
  AssertMayWaitForDisk();
  using Before = HiddenNameNotes::Before;
  constexpr Before kNone = {};
  constexpr Before kKnown = {.on_this_boot = true};
  constexpr Before kMissed = {.on_this_boot = true,
                              .cache_missed_removals = true};
  struct Run {
    std::string_view boot;
    Before before;
  };
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes notes, OpenIn(*db));
  // A new cache first: an earlier one may have been there on this boot.
  for (const Run &run : {Run{.boot = kBoot, .before = kMissed},
                         Run{.boot = kBoot, .before = kMissed},
                         Run{.boot = kNextBoot, .before = kNone},
                         Run{.boot = kNextBoot, .before = kKnown}}) {
    EXPECT_THAT(notes.BeginRun(run.boot), IsOkAndHolds(run.before)) << run.boot;
    ASSERT_THAT(SetBootId(*db, run.boot), IsOk());
  }
}

TEST_F(HiddenNameNotesTest, ALaterRunFindsTheDirectories) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes killed, Open());
  EXPECT_THAT(killed.Directories(), IsOkAndHolds(IsEmpty()));
  NotedDirectory next_boot = Noted();
  next_boot.boot_id = std::string(kNextBoot);
  NotedDirectory next_connection = Noted();
  next_connection.connection = 1;
  NotedDirectory other_type = Noted();
  other_type.directory.handle_type = 1;
  for (const NotedDirectory &noted :
       {Noted(), next_boot, next_connection, other_type, Noted()}) {
    ASSERT_THAT(killed.Note(noted, Durability::kNormal), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes later, Open());
  EXPECT_THAT(later.Directories(),
              IsOkAndHolds(ElementsAre(Noted(), next_boot, next_connection,
                                       other_type)));
  // One with none any more goes, with the notes of every run.
  ASSERT_THAT(later.Forget(Handle()), IsOk());
  EXPECT_THAT(later.Directories(), IsOkAndHolds(ElementsAre(other_type)));
}

TEST_F(HiddenNameNotesTest, ALaterRunFindsTheNameThatDidNotComeBack) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes killed, Open());
  EXPECT_THAT(killed.Taken(), IsOkAndHolds(Eq(std::nullopt)));
  ASSERT_THAT(killed.Take(Name()), IsOk());
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes later, Open());
  EXPECT_THAT(later.Taken(), IsOkAndHolds(Name()));
  // A second one would take the first one's place, and its file's name.
  EXPECT_THAT(later.Take(Name()),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(later.GiveBack(), IsOk());
  EXPECT_THAT(later.Taken(), IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(later.Take(Name()), IsOk());
}

// A late request's objects are known to every run of the boot, and to none of
// the next. One that was found first and is then changed is a changed one.
TEST_F(HiddenNameNotesTest, ABootSettlesWhatALateRequestChanges) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes notes, OpenIn(*db));
  LateObject found = Late();
  found.changed = false;
  LateObject another = Late();
  another.object.handle_type = 1;
  another.ino = 2;
  ASSERT_THAT(HiddenNameNotes::NoteLate(*db, {{found, another}}, kBoot),
              IsOk());
  EXPECT_THAT(notes.Late(), IsOkAndHolds(ElementsAre(found, another)));
  ASSERT_THAT(HiddenNameNotes::NoteLate(*db, {{Late()}}, kBoot), IsOk());
  ASSERT_THAT(HiddenNameNotes::NoteLate(*db, {{found}}, kBoot), IsOk());
  ASSERT_THAT(notes.BeginRun(kBoot), IsOk());
  EXPECT_THAT(notes.Late(), IsOkAndHolds(ElementsAre(Late(), another)));
  ASSERT_THAT(notes.BeginRun(kNextBoot), IsOk());
  EXPECT_THAT(notes.Late(), IsOkAndHolds(IsEmpty()));
}

// What another program, or a disk, has made of the rows.
TEST_F(HiddenNameNotesTest, RowsThatAreNotDcfssAreErrors) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes notes, OpenIn(*db));
  ASSERT_THAT(notes.Note(Noted(), Durability::kNormal), IsOk());
  ASSERT_THAT(notes.Take(Name()), IsOk());
  ASSERT_THAT(HiddenNameNotes::NoteLate(*db, {{Late()}}, kBoot), IsOk());
  for (std::string_view table :
       {"noted_directories", "taken_name", "late_objects"}) {
    ASSERT_THAT(
        db->Exec(absl::StrCat("UPDATE ", table, " SET handle_type = 1 << 40")),
        IsOk());
  }
  EXPECT_THAT(notes.Directories(), Not(IsOk()));
  EXPECT_THAT(notes.Taken(), Not(IsOk()));
  EXPECT_THAT(notes.Late(), Not(IsOk()));
}

TEST_F(HiddenNameNotesTest, WhatDiffersInOneThingIsAnother) {
  NotedDirectory other_boot = Noted();
  other_boot.boot_id = kNextBoot;
  NotedDirectory other_connection = Noted();
  other_connection.connection = 1;
  NotedDirectory other_directory = Noted();
  other_directory.directory.handle_type = 1;
  EXPECT_THAT((std::array{other_boot, other_connection, other_directory}),
              testing::Each(testing::Ne(Noted())));
  TakenName other_name = Name();
  other_name.name = "b";
  TakenName other_hidden_name = Name();
  other_hidden_name.hidden_name = "b";
  TakenName elsewhere = Name();
  elsewhere.directory.handle_type = 1;
  EXPECT_THAT((std::array{other_name, other_hidden_name, elsewhere}),
              testing::Each(testing::Ne(Name())));
  LateObject other_object = Late();
  other_object.object.handle_type = 1;
  LateObject other_ino = Late();
  other_ino.ino = 2;
  LateObject found = Late();
  found.changed = false;
  EXPECT_THAT((std::array{other_object, other_ino, found}),
              testing::Each(testing::Ne(Late())));
  using Before = HiddenNameNotes::Before;
  EXPECT_NE(Before{}, Before{.on_this_boot = true});
  EXPECT_NE(Before{}, Before{.cache_missed_removals = true});
}

// SQLite refuses what a statement does once it has let `left` others pass
// (sqlite3_set_authorizer). What sets the safety level of a transaction is
// Connection's own (bedrock's sqlite_test).
struct Refusal {
  int left = 0;
  bool refused = false;

  void Set(::sqlite3 *absl_nullable db) {
    sqlite3_set_authorizer(
        db,
        [](void *absl_nonnull refusal, int action, auto name, auto, auto,
           auto) {
          auto &r = *static_cast<Refusal *>(refusal);
          bool sets_level = action == SQLITE_PRAGMA &&
                            absl::NullSafeStringView(name) == "synchronous";
          if (sets_level || r.left-- != 0) return SQLITE_OK;
          r.refused = true;
          return SQLITE_DENY;
        },
        this);
  }
};

// Whichever statement of a call fails, the call does.
TEST_F(HiddenNameNotesTest, EachStatementThatFailsIsSaid) {
  AssertMayWaitForDisk();
  struct Case {
    std::string name;
    absl::AnyInvocable<absl::Status(HiddenNameNotes &, sqlite3::Connection &)
                           const>
        call;
  };
  Case cases[] = {
      {.name = "begin",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.BeginRun(kBoot).status();
           }},
      {.name = "note",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.Note(Noted(), Durability::kNormal);
           }},
      {.name = "forget",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.Forget(Handle());
           }},
      {.name = "directories",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.Directories().status();
           }},
      {.name = "take",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.Take(Name());
           }},
      {.name = "taken",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.Taken().status();
           }},
      {.name = "give back",
       .call =
           [](HiddenNameNotes &n, sqlite3::Connection &) {
             AssertMayWaitForDisk();
             return n.GiveBack();
           }},
      {.name = "note late",
       .call =
           [](HiddenNameNotes &, sqlite3::Connection &db) {
             return HiddenNameNotes::NoteLate(db, {{Late()}}, kBoot);
           }},
      {.name = "late", .call = [](HiddenNameNotes &n, sqlite3::Connection &) {
         AssertMayWaitForDisk();
         return n.Late().status();
       }}};
  std::string directory = path_;
  for (const Case &c : cases) {
    Refusal refusal;
    for (int before = 0; before == 0 || refusal.refused; ++before) {
      SCOPED_TRACE(absl::StrCat(c.name, " after ", before));
      path_ = absl::StrCat(directory, ".", c.name, before);
      ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
      ASSERT_OK_AND_ASSIGN(HiddenNameNotes notes, OpenIn(*db));
      refusal = {.left = before};
      refusal.Set(db->Get());
      EXPECT_EQ(c.call(notes, *db).ok(), !refusal.refused);
    }
  }
  for (std::string_view kind : {"new", "made"}) {
    Refusal refusal;
    for (int before = 0; before == 0 || refusal.refused; ++before) {
      SCOPED_TRACE(absl::StrCat(kind, " after ", before));
      path_ = absl::StrCat(directory, ".", kind, before);
      if (kind == "made") ASSERT_THAT(Open(), IsOk());
      ASSERT_OK_AND_ASSIGN(sqlite3::Connection * db, Connect());
      refusal = {.left = before};
      refusal.Set(db->Get());
      EXPECT_EQ(OpenIn(*db).ok(), !refusal.refused);
    }
  }
}

}  // namespace
}  // namespace dcfs
