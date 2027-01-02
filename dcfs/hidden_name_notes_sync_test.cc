// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which of the notes of hidden names a power loss may take: each that a later
// run must have is synced before the call returns, and no other is, which
// would wake a disk that sleeps.
#include <cstdint>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/cache.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/migrate.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/io_counts.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using sqlite3::Durability;

int64_t Syncs() { return IoCountsNow().cache.sync_calls; }

TEST(HiddenNameNotesSyncTest, WhatALaterRunMustHaveIsSynced) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       MakeTempDirectory(testing::TempDir(), "notes_"));
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Connection db,
      sqlite3::ConnectionFactory{.path = absl::StrCat(dir, "/n")}.Open());
  ASSERT_THAT(Migrate(db, RootIdentity()), IsOk());
  // (A new log's header is synced in any case: sqlite3.c:walFrames, SQLite
  // 3.53.4.)
  ASSERT_THAT(db.MakeDurable(), IsOk());
  Cache cache(db);
  int64_t before = Syncs();
  ASSERT_OK_AND_ASSIGN(
      HiddenNameNotes notes,
      HiddenNameNotes::Open(cache, []() -> absl::StatusOr<HiddenNameKey> {
        return HiddenNameKey();
      }));
  EXPECT_EQ(Syncs(), before + 1);

  // Also if nothing changes: an earlier run may have left something unsynced.
  for (int run = 0; run < 2; ++run) {
    before = Syncs();
    EXPECT_THAT(notes.BeginRun("0d1f"), IsOk());
    EXPECT_GT(Syncs(), before);
  }

  NotedDirectory noted = {.directory = {.handle_type = 1, .bytes = {1}},
                          .boot_id = "0d1f",
                          .connection = 1};
  before = Syncs();
  EXPECT_THAT(notes.Note(noted, Durability::kNormal), IsOk());
  EXPECT_EQ(Syncs(), before);
  // It is there, but not synced yet.
  EXPECT_THAT(notes.Note(noted, Durability::kSync), IsOk());
  EXPECT_GT(Syncs(), before);

  before = Syncs();
  EXPECT_THAT(notes.Forget(noted.directory), IsOk());
  EXPECT_EQ(Syncs(), before);

  EXPECT_THAT(
      notes.Take(
          {.directory = noted.directory, .name = "b", .hidden_name = "hidden"}),
      IsOk());
  EXPECT_GT(Syncs(), before);
  before = Syncs();
  EXPECT_THAT(notes.GiveBack(), IsOk());
  EXPECT_GT(Syncs(), before);
}

}  // namespace
}  // namespace dcfs
