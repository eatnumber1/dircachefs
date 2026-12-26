// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_name_notes.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/globals.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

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
TakenName Name() {
  return {.directory = Handle(), .name = "\xff\nb", .hidden_name = ".hidden"};
}

class HiddenNameNotesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(testing::TempDir(), "notes_"));
    path_ = absl::StrCat(dir, "/", HiddenNameNotesFor("x.db"));
  }

  absl::StatusOr<sqlite3::Connection> Connect() const {
    return sqlite3::ConnectionFactory{.path = path_}.Open();
  }

  // Called again while the last one is open, a later run after a kill.
  absl::StatusOr<HiddenNameNotes> Open() {
    ASSIGN_OR_RETURN(sqlite3::Connection db, Connect());
    return HiddenNameNotes::Open(std::move(db),
                                 [this]() -> absl::StatusOr<HiddenNameKey> {
                                   ++keys_made_;
                                   return kKey;
                                 });
  }

  std::string path_;
  int keys_made_ = 0;
};

TEST_F(HiddenNameNotesTest, EachCacheHasItsOwn) {
  EXPECT_EQ(HiddenNameNotesFor("x.db"), "hidden-name-key.x.db");
}

TEST_F(HiddenNameNotesTest, TheKeyIsMadeOnce) {
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes first, Open());
  EXPECT_EQ(first.key().bytes, kKey.bytes);
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes second, Open());
  EXPECT_EQ(second.key().bytes, kKey.bytes);
  EXPECT_EQ(keys_made_, 1);
}

TEST_F(HiddenNameNotesTest, WithNoKeyThereAreNoNotes) {
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Connect());
  EXPECT_THAT(HiddenNameNotes::Open(std::move(db),
                                    []() -> absl::StatusOr<HiddenNameKey> {
                                      return AbortedErrorBuilder()
                                             << "no numbers";
                                    }),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(Open(), IsOk());
  EXPECT_EQ(keys_made_, 1);
}

TEST_F(HiddenNameNotesTest, AnotherProgramsDatabaseIsRefused) {
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Connect());
  ASSERT_THAT(db.Exec("CREATE TABLE theirs (x INTEGER)"), IsOk());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("not dcfs's")));
  // Nor is one that has no table yet, but a mark, made dcfs's.
  ASSERT_THAT(db.Exec("DROP TABLE theirs"), IsOk());
  ASSERT_THAT(db.Exec("PRAGMA user_version = 1"), IsOk());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(db.Exec("PRAGMA user_version = 0"), IsOk());
  ASSERT_THAT(db.Exec("PRAGMA application_id = 1"), IsOk());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_EQ(keys_made_, 0);
}

// Not even by who logs each statement with its values.
TEST_F(HiddenNameNotesTest, TheKeyIsNotLogged) {
  constexpr int kEachStatement = 3;
  int before = absl::SetVLogLevel("sqlite", kEachStatement);
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(_, _, HasSubstr("INSERT INTO run"))).Times(AtLeast(1));
  EXPECT_CALL(log, Log(_, _, HasSubstr("0100030405"))).Times(0);
  log.StartCapturingLogs();
  EXPECT_THAT(Open(), IsOk());
  EXPECT_THAT(Open(), IsOk());
  log.StopCapturingLogs();
  absl::SetVLogLevel("sqlite", before);
}

TEST_F(HiddenNameNotesTest, ALostKeyIsNotMadeAgain) {
  ASSERT_THAT(Open(), IsOk());
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Connect());
  ASSERT_THAT(db.Exec("DELETE FROM run"), IsOk());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("0 bytes")));
  EXPECT_EQ(keys_made_, 1);
}

TEST_F(HiddenNameNotesTest, AnotherVersionIsRefused) {
  ASSERT_THAT(Open(), IsOk());
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Connect());
  ASSERT_THAT(db.Exec("PRAGMA user_version = 2"), IsOk());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("version 2")));
}

TEST_F(HiddenNameNotesTest, AKeyOfAnotherSizeIsRefusedAndNotQuoted) {
  ASSERT_THAT(Open(), IsOk());
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Connect());
  ASSERT_THAT(db.Exec("UPDATE run SET key = x'414243'"), IsOk());
  absl::Status opened = Open().status();
  EXPECT_THAT(opened, StatusIs(absl::StatusCode::kFailedPrecondition,
                               HasSubstr("3 bytes")));
  EXPECT_THAT(opened.ToString(), Not(HasSubstr("ABC")));
}

// Whether this boot had a run, and whether the cache was there for it: one that
// was not has to doubt what it reads until the next boot.
TEST_F(HiddenNameNotesTest, SaysWhetherThisBootHadARunThatTheCacheMissed) {
  using Before = HiddenNameNotes::Before;
  constexpr std::string_view kThirdBoot = "9a07";
  struct Run {
    std::string_view boot;
    std::optional<std::string> cache_boot;
    Before before;
  };
  constexpr Before kNone = {};
  constexpr Before kKnown = {.on_this_boot = true};
  constexpr Before kMissed = {.on_this_boot = true,
                              .cache_missed_removals = true};
  auto expect = [](HiddenNameNotes notes, const std::vector<Run> &runs) {
    for (const Run &run : runs) {
      EXPECT_THAT(notes.BeginRun(run.boot, run.cache_boot),
                  IsOkAndHolds(run.before))
          << run.boot << " after " << testing::PrintToString(run.cache_boot);
    }
  };
  std::string boot(kBoot);
  std::string next(kNextBoot);
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes made, Open());
  // The notes are new, or were lost: only the cache knows of a run.
  expect(std::move(made),
         {{.boot = kBoot, .cache_boot = boot, .before = kKnown},
          {.boot = kBoot, .cache_boot = boot, .before = kKnown},
          {.boot = kNextBoot, .cache_boot = boot, .before = kNone},
          {.boot = kNextBoot, .cache_boot = next, .before = kKnown},
          // Deleted, and the runs after that.
          {.boot = kNextBoot, .cache_boot = std::nullopt, .before = kMissed},
          {.boot = kNextBoot, .cache_boot = next, .before = kMissed},
          // A new boot, with a new cache.
          {.boot = kBoot, .cache_boot = std::nullopt, .before = kNone},
          {.boot = kBoot, .cache_boot = boot, .before = kKnown},
          // An older cache, put back.
          {.boot = kBoot, .cache_boot = next, .before = kMissed},
          {.boot = kThirdBoot, .cache_boot = boot, .before = kNone}});
  path_ += ".lost";
  ASSERT_OK_AND_ASSIGN(HiddenNameNotes lost, Open());
  expect(std::move(lost),
         {{.boot = kBoot, .cache_boot = std::nullopt, .before = kMissed}});
}

TEST_F(HiddenNameNotesTest, ALaterRunFindsTheDirectories) {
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
  EXPECT_THAT(later.Close(), IsOk());
}

}  // namespace
}  // namespace dcfs
