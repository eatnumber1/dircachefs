// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <string>
#include <utility>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr uint32_t kConnection = 7;

absl::StatusOr<HiddenFiles> NewFiles() {
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  ASSIGN_OR_RETURN(HiddenNameNotes notes,
                   HiddenNameNotes::Open(std::move(db),
                                         []() -> absl::StatusOr<HiddenNameKey> {
                                           return HiddenNameKey();
                                         }));
  return HiddenFiles(std::move(notes), "boot", kConnection);
}

NameInDirectory In(int64_t directory, const std::string &name) {
  return {.directory = directory, .name = name};
}

// Each name counts once, for its own file, until it goes.
TEST(HiddenFilesTest, KnowsTheNamesOfEachFile) {
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  EXPECT_EQ(files.LinksOf(1), 0u);
  EXPECT_THAT(files.NamesOf(1), IsEmpty());
  files.Add(1, In(1, "a"));
  files.Add(1, In(1, "a"));
  EXPECT_EQ(files.LinksOf(1), 1u);
  files.Add(1, In(1, "b"));
  files.Add(1, In(2, "a"));
  files.Add(2, In(1, "c"));
  EXPECT_THAT(files.NamesOf(1),
              ElementsAre(In(1, "a"), In(1, "b"), In(2, "a")));
  EXPECT_EQ(files.LinksOf(1), 3u);
  files.Remove(1, In(1, "a"));
  files.Remove(1, In(1, "a"));
  EXPECT_EQ(files.LinksOf(1), 2u);
  files.Remove(1, In(1, "b"));
  files.Remove(1, In(2, "a"));
  files.Remove(1, In(2, "a"));
  EXPECT_EQ(files.LinksOf(1), 0u);
  EXPECT_EQ(files.LinksOf(2), 1u);
}

TEST(HiddenFilesTest, MakesANameThatItKnowsAndNotesItsDirectory) {
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  HiddenNameFile file = {.ino = 1,
                         .handle = {.handle_type = 1, .bytes = {1}},
                         .directory = {.handle_type = 1, .bytes = {2}}};
  EXPECT_THAT(files.Note(file.directory, sqlite3::Durability::kNormal), IsOk());
  std::string name = files.Make(file, /*directory=*/2, /*random=*/1);
  EXPECT_TRUE(IsHiddenName(files.key(), name, file));
  EXPECT_THAT(files.NamesOf(1), ElementsAre(In(2, name)));
  EXPECT_THAT(
      files.Directories(),
      IsOkAndHolds(ElementsAre(NotedDirectory{.directory = file.directory,
                                              .boot_id = "boot",
                                              .connection = kConnection})));
}

TEST(HiddenFilesTest, KnowsByWhichNamesAFileWasOpened) {
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  files.Opened(1, In(1, "a"));
  EXPECT_TRUE(files.MayBeOpenBy(1, In(1, "a")));
  EXPECT_FALSE(files.MayBeOpenBy(1, In(2, "a")));
  EXPECT_FALSE(files.MayBeOpenBy(2, In(1, "a")));
  files.Renamed(1, In(1, "a"), In(2, "b"));
  EXPECT_FALSE(files.MayBeOpenBy(1, In(1, "a")));
  EXPECT_TRUE(files.MayBeOpenBy(1, In(2, "b")));
  // Not by a name that it was not opened by.
  files.Renamed(1, In(1, "c"), In(1, "d"));
  files.Renamed(2, In(1, "c"), In(1, "d"));
  EXPECT_FALSE(files.MayBeOpenBy(1, In(1, "d")));
  EXPECT_FALSE(files.MayBeOpenBy(2, In(1, "d")));
  files.OpenedByAny(1);
  EXPECT_TRUE(files.MayBeOpenBy(1, In(1, "d")));
  files.Forgotten(1);
  EXPECT_FALSE(files.MayBeOpenBy(1, In(2, "b")));
}

}  // namespace
}  // namespace dcfs
