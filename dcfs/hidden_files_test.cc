// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <fcntl.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/cache.h"
#include "dcfs/change_clock.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/migrate.h"
#include "dcfs/silly_renames.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/mount_stats_text.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;

constexpr uint32_t kConnection = 7;

class HiddenFilesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(testing::TempDir(), "files_"));
    ASSERT_OK_AND_ASSIGN(
        db_, sqlite3::ConnectionFactory{.path = dir + "/x.db"}.Open());
    ASSERT_THAT(Migrate(db_, RootIdentity()), IsOk());
  }

  // With the notes of the cache `db_`, which has a run once more.
  absl::StatusOr<HiddenFiles> NewFiles()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    ASSIGN_OR_RETURN(
        HiddenNameNotes notes,
        HiddenNameNotes::Open(cache_, []() -> absl::StatusOr<HiddenNameKey> {
          return HiddenNameKey();
        }));
    std::string path = absl::StrCat(testing::TempDir(), "/mountstats");
    ASSIGN_OR_RETURN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT | O_TRUNC, 0600));
    std::string text = MountStatsText(0);
    RETURN_IF_ERROR(BackingPwrite(file, text.data(), text.size(), 0).status());
    ASSIGN_OR_RETURN(SillyRenames renames, SillyRenames::Make(std::move(file)));
    HiddenFiles files(notes, "boot", std::move(renames));
    files.SetConnection(kConnection);
    return files;
  }

  sqlite3::Connection db_;
  Cache cache_{db_};
};

NameInDirectory In(int64_t directory, const std::string &name) {
  return {.directory = directory, .name = name};
}

// A start needs both the notes with their key and the client's counts.
TEST_F(HiddenFilesTest, OpensOnlyWithNotesAndCounts) {
  AssertMayWaitForDisk();
  auto open = [&](FileDescriptor mountstats, const absl::Status &key) {
    AssertMayWaitForDisk();
    return HiddenFiles::Open(cache_, "boot", std::move(mountstats),
                             [&]() -> absl::StatusOr<HiddenNameKey> {
                               if (!key.ok()) return key;
                               return HiddenNameKey();
                             })
        .status();
  };
  absl::Status no_key = absl::UnavailableError("no random numbers");
  EXPECT_EQ(open(FileDescriptor(), no_key), no_key);
  // A descriptor that cannot be read.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor unreadable,
      BackingOpenat(DirFd::kCwd, testing::TempDir(), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(open(std::move(unreadable), absl::OkStatus()), Not(IsOk()));
}

// What a killed run's last request may still change: by its handle, and by its
// nodeid once one is known. A name that is first found in what the request
// itself changes may be of its making, but not one in what was found so.
TEST_F(HiddenFilesTest, KnowsWhatALateRequestMayChange) {
  AssertMayWaitForDisk();
  constexpr int64_t kChanged = 2;
  constexpr int64_t kFound = 3;
  constexpr int64_t kOther = 4;
  LateObject changed = {
      .object = {.handle_type = 1, .bytes = {0}}, .ino = 1, .changed = true};
  LateObject found = {.object = {.handle_type = 1, .bytes = {1}}, .ino = 2};
  ChangeClock answers;
  AnswerMark mark(answers, {{kChanged, kFound}});
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  ASSERT_THAT(files.AddLate(db_, {{changed, found}}), IsOk());
  ASSERT_OK_AND_ASSIGN(HiddenFiles next, NewFiles());
  ASSERT_THAT(next.BeginRun(), IsOk());
  for (HiddenFiles *run : {&files, &next}) {
    EXPECT_FALSE(run->IsLate(kChanged));
    run->NoteHandle(mark, kChanged, changed.object);
    run->NoteHandle(mark, kFound, found.object);
    run->NoteHandle(mark, kOther, {.handle_type = 1, .bytes = {2}});
    EXPECT_TRUE(run->IsLate(kChanged));
    EXPECT_TRUE(run->IsSuspect(kFound));
    EXPECT_FALSE(run->IsLate(kOther));
    EXPECT_TRUE(run->MayGetLateName(kChanged));
    EXPECT_FALSE(run->MayGetLateName(kFound));
    EXPECT_FALSE(run->MayGetLateName(kOther));
    EXPECT_THAT(run->Marked(), ElementsAre(kChanged, kFound));
  }
  // A start that cannot read them does not serve.
  ASSERT_THAT(db_.Exec("UPDATE late_objects SET handle_type = 1 << 40"),
              IsOk());
  EXPECT_THAT(next.BeginRun(), Not(IsOk()));
}

// Each name counts once, for its own file, until it goes.
TEST_F(HiddenFilesTest, KnowsTheNamesOfEachFile) {
  AssertMayWaitForDisk();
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

TEST_F(HiddenFilesTest, MakesANameThatItKnowsAndNotesItsDirectory) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  HiddenNameFile file = {.ino = 1,
                         .handle = {.handle_type = 1, .bytes = {1}},
                         .directory = {.handle_type = 1, .bytes = {2}}};
  constexpr int64_t kId = 9;
  EXPECT_THAT(files.Note(file.directory, sqlite3::Durability::kNormal), IsOk());
  std::string name = files.Make(file, kId, /*directory=*/2, /*random=*/1);
  EXPECT_TRUE(IsHiddenName(files.key(), name, file));
  EXPECT_THAT(files.NamesOf(1), ElementsAre(In(2, name)));
  EXPECT_THAT(files.WaitingIn(2), IsEmpty());
  files.Forgotten(kId);
  EXPECT_THAT(files.WaitingIn(2), ElementsAre(HiddenFiles::HiddenName{
                                      .ino = 1, .name = In(2, name)}));
  EXPECT_THAT(files.WaitingIn(1), IsEmpty());
  EXPECT_THAT(files.Marked(), ElementsAre(2, kId));
  EXPECT_TRUE(files.IsMarked(2));
  EXPECT_TRUE(files.IsMarked(kId));
  files.Remove(1, In(2, name));
  EXPECT_THAT(files.WaitingIn(2), IsEmpty());
  EXPECT_THAT(files.Marked(), IsEmpty());
  EXPECT_FALSE(files.IsMarked(2));
  EXPECT_FALSE(files.IsMarked(kId));
  EXPECT_THAT(
      files.Directories(),
      IsOkAndHolds(ElementsAre(NotedDirectory{.directory = file.directory,
                                              .boot_id = "boot",
                                              .connection = kConnection})));
}

// A name of an earlier run waits, unless a program of its mount may have it.
TEST_F(HiddenFilesTest, TakesInANameThatItFinds) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  HiddenFiles::HiddenName found = {.ino = 1, .name = In(2, "a")};
  EXPECT_TRUE(files.Found(1, found.name));
  EXPECT_FALSE(files.Found(1, found.name));
  EXPECT_THAT(files.WaitingIn(2), ElementsAre(found));
  EXPECT_THAT(files.Marked(), ElementsAre(2));
  files.KeepPrior(found);
  EXPECT_THAT(files.WaitingIn(2), IsEmpty());
  // Moved, it is what it was.
  constexpr int64_t kMovedTo = 3;
  HiddenFiles::HiddenName moved = {.ino = 1, .name = In(kMovedTo, "b")};
  files.Add(1, moved.name);
  files.Move(1, found.name, moved.name);
  EXPECT_THAT(files.Names(), ElementsAre(moved));
  EXPECT_THAT(files.Marked(), ElementsAre(kMovedTo));
  EXPECT_TRUE(files.HasPrior());
  EXPECT_THAT(files.EndPrior(), ElementsAre(moved));
  EXPECT_FALSE(files.HasPrior());
  files.Wait(1, moved.name);
  files.Add(1, found.name);
  files.Move(1, moved.name, found.name);
  EXPECT_THAT(files.WaitingIn(2), ElementsAre(found));
}

// A file of an earlier run that this one hid too: the earlier name does not
// wait at the kernel's FORGET, as a program of the earlier mount may have it,
// and is not let go before that, as one of this run's may.
TEST_F(HiddenFilesTest, ANameOfAnEarlierRunNeedsBothGone) {
  AssertMayWaitForDisk();
  constexpr int64_t kId = 9;
  HiddenNameFile file = {.ino = 1,
                         .handle = {.handle_type = 1, .bytes = {1}},
                         .directory = {.handle_type = 1, .bytes = {2}}};
  HiddenFiles::HiddenName prior = {.ino = 1, .name = In(2, "a")};
  for (bool forgotten : {false, true}) {
    SCOPED_TRACE(forgotten);
    ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
    ASSERT_TRUE(files.Found(1, prior.name));
    files.KeepPrior(prior);
    HiddenFiles::HiddenName own = {
        .ino = 1,
        .name = In(2, files.Make(file, kId, /*directory=*/2, /*random=*/1))};
    if (forgotten) files.Forgotten(kId);
    if (forgotten) EXPECT_THAT(files.WaitingIn(2), ElementsAre(own));
    if (forgotten) {
      EXPECT_THAT(files.EndPrior(), ElementsAre(prior));
    } else {
      EXPECT_THAT(files.EndPrior(), IsEmpty());
      files.Forgotten(kId);
      EXPECT_THAT(files.WaitingIn(2),
                  testing::UnorderedElementsAre(own, prior));
    }
  }
}

TEST_F(HiddenFilesTest, DoubtsANameUntilItIsSettledOrGone) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  for (std::string name : {"a", "b"}) {
    files.Add(1, In(1, name));
    files.Doubt(1, In(1, name));
  }
  files.EndDoubt(1, In(1, "a"));
  files.EndDoubt(2, In(1, "a"));
  EXPECT_THAT(files.DoubtedOf(1), ElementsAre(In(1, "b")));
  files.Remove(1, In(1, "b"));
  EXPECT_THAT(files.DoubtedOf(1), IsEmpty());
  EXPECT_EQ(files.LinksOf(1), 1u);
}

// Another name that waits in the directory does not make this one wait.
TEST_F(HiddenFilesTest, EachNameWaitsByItself) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  HiddenFiles::HiddenName prior = {.ino = 1, .name = In(1, "a")};
  files.Add(1, prior.name);
  files.KeepPrior(prior);
  files.Add(1, In(1, "b"));
  files.Add(2, In(1, "c"));
  files.Wait(2, In(1, "c"));
  EXPECT_THAT(files.EndPrior(), IsEmpty());
  files.KeepPrior(prior);
  files.Wait(1, In(1, "b"));
  EXPECT_THAT(files.EndPrior(), ElementsAre(prior));
}

TEST_F(HiddenFilesTest, ANameIsThatOfItsFileInItsDirectory) {
  HiddenFiles::HiddenName name = {.ino = 1, .name = In(1, "a")};
  EXPECT_EQ(name, (HiddenFiles::HiddenName{.ino = 1, .name = In(1, "a")}));
  EXPECT_FALSE(name == (HiddenFiles::HiddenName{.ino = 2, .name = name.name}));
  EXPECT_FALSE(name == (HiddenFiles::HiddenName{.ino = 1, .name = In(2, "a")}));
  EXPECT_FALSE(name == (HiddenFiles::HiddenName{.ino = 1, .name = In(1, "b")}));
}

TEST_F(HiddenFilesTest, WithoutItsNotesItForgetsNone) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  ASSERT_THAT(db_.Exec("INSERT INTO noted_directories (handle_type, handle, "
                       "boot_id, connection) VALUES (1 << 40, x'00', 'boot', "
                       "1)"),
              IsOk());
  EXPECT_THAT(files.ForgetDirectories(), Not(IsOk()));
}

// The first time that is kept is that of the program's last change.
TEST_F(HiddenFilesTest, KeepsTheFirstTimeUntilAProgramsChange) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  constexpr absl::Time kFirst = absl::FromUnixSeconds(1);
  constexpr uint64_t kIno = 7;
  constexpr uint64_t kOtherIno = 8;
  EXPECT_EQ(files.KeptTime(kIno), std::nullopt);
  files.KeepTime(kIno, /*directory=*/1, kFirst);
  files.KeepTime(kIno, /*directory=*/1, absl::FromUnixSeconds(2));
  files.KeepTime(kOtherIno, /*directory=*/2, kFirst);
  EXPECT_EQ(files.KeptTime(kIno), kFirst);
  EXPECT_THAT(files.DirectoriesWithTimes(), ElementsAre(1, 2));
  files.DropTime(/*directory=*/1);
  EXPECT_EQ(files.KeptTime(kIno), std::nullopt);
  EXPECT_EQ(files.KeptTime(kOtherIno), kFirst);
  files.DropTimeOf(kOtherIno);
  EXPECT_EQ(files.KeptTime(kOtherIno), std::nullopt);
}

TEST_F(HiddenFilesTest, RemembersANameThatIsToComeBack) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  FileHandle directory = {.handle_type = 1, .bytes = {2}};
  auto is_of = [](uint64_t ino) {
    return Optional(Field(&HiddenFiles::Unreturned::ino, ino));
  };
  EXPECT_EQ(files.unreturned(), std::nullopt);
  EXPECT_THAT(
      files.Take({.name = In(2, "a"), .hidden_name = "h", .ino = 1}, directory),
      IsOk());
  EXPECT_THAT(files.unreturned(), is_of(1));
  // One at a time.
  EXPECT_THAT(
      files.Take({.name = In(2, "b"), .hidden_name = "i", .ino = 2}, directory),
      Not(IsOk()));
  EXPECT_THAT(files.unreturned(), is_of(1));
  EXPECT_THAT(files.GiveBack(), IsOk());
  EXPECT_EQ(files.unreturned(), std::nullopt);
}

TEST_F(HiddenFilesTest, KnowsByWhichNamesAFileWasOpened) {
  AssertMayWaitForDisk();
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

// A directory that may have a name of the client's is suspect with its files,
// and so is what is recorded of them, until it is known to have none.
TEST_F(HiddenFilesTest, SuspectsADirectoryAndItsFilesUntilItHasNone) {
  AssertMayWaitForDisk();
  constexpr int64_t kDirectory = 2;
  constexpr int64_t kFile = 3;
  constexpr int64_t kOther = 4;
  ChangeClock answers;
  AnswerMark mark(answers, {{kDirectory, kFile, kOther}});
  ASSERT_OK_AND_ASSIGN(HiddenFiles files, NewFiles());
  EXPECT_FALSE(files.IsSuspect(kDirectory));
  files.Suspect(mark, kDirectory, std::to_array({kFile}));
  files.Suspect(mark, kDirectory, std::to_array({kOther}));
  files.Suspect(mark, kOther, {});
  EXPECT_THAT(files.ClientsNamesIn(kDirectory), IsEmpty());
  files.FoundClientsName(mark, kDirectory, "b");
  files.FoundClientsName(mark, kDirectory, "a");
  files.FoundClientsName(mark, kDirectory, "b");
  EXPECT_THAT(files.ClientsNamesIn(kDirectory), ElementsAre("a", "b"));
  EXPECT_THAT(files.ClientsNamesIn(kFile), IsEmpty());
  EXPECT_THAT(files.Marked(), ElementsAre(kDirectory, kFile, kOther));
  for (int64_t id : {kDirectory, kFile, kOther}) {
    EXPECT_TRUE(files.IsSuspect(id));
    EXPECT_TRUE(files.IsMarked(id));
  }
  EXPECT_TRUE(files.MayHaveClientsName(kDirectory));
  EXPECT_FALSE(files.MayHaveClientsName(kFile));
  EXPECT_THAT(files.EndSuspicion(mark, kFile), IsEmpty());
  EXPECT_THAT(files.EndSuspicion(mark, kDirectory), ElementsAre(kFile, kOther));
  EXPECT_THAT(files.ClientsNamesIn(kDirectory), IsEmpty());
  EXPECT_THAT(files.Marked(), ElementsAre(kOther));
  EXPECT_FALSE(files.IsSuspect(kDirectory));
  EXPECT_FALSE(files.IsMarked(kFile));
  EXPECT_TRUE(files.IsSuspect(kOther));
}

}  // namespace
}  // namespace dcfs
