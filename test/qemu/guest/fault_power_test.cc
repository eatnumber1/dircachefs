// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Power cuts under a running dcfs (docs/design.md, "A power loss or kernel
// crash" and "Sync points"), each placed in a change's phases by freezing a
// filesystem. A disk keeps what had reached it. After a cut, everything that a
// new run serves is what the backing filesystem has.
#include <bits/time.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cut_arm.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::Not;

// The words that run-qemu.sh --power-cut puts on the kernel's command line.
struct RealCut {
  std::string test;  // that the machine is booted for; empty for no real cut
  bool second_boot = false;
};

RealCut ReadRealCut() {
  absl::StatusOr<std::string> cmdline = ReadFileToString("/proc/cmdline");
  CHECK_OK(cmdline);
  RealCut cut;
  for (std::string_view word :
       absl::StrSplit(absl::StripAsciiWhitespace(*cmdline), ' ')) {
    if (word == "dcfs_boot=2") cut.second_boot = true;
    if (absl::ConsumePrefix(&word, "dcfs_scenario=")) cut.test = word;
  }
  return cut;
}

const RealCut &TheRealCut() {
  static const absl::NoDestructor<RealCut> kCut(ReadRealCut());
  return *kCut;
}

bool CutIsReal() { return !TheRealCut().test.empty(); }

// The line at which run-qemu.sh kills the machine.
constexpr std::string_view kCutMarker = "DCFS-POWER-CUT-NOW";

// An access time that relatime moves at the next read, as it is over a day old.
constexpr time_t kOldTime = 1'000'000'000;

// Two ways to cut. In one boot, both disks drop every write from one instant
// on, and both filesystems are then mounted again. Or the machine is really
// killed: the first boot of a test runs up to Cut(), and the second, over the
// same disks, runs the rest. What must hold is the same, so the second shows
// that the first is a fair stand-in for a power cut.
class FaultPowerTest : public FaultyDisksTest {
 protected:
  FaultPowerTest() : FaultyDisksTest(DCFS_BACKING_FSTYPE) {}

  // Two directories that dcfs has listed and two that it has not.
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultyDisksTest::SetUp());
    if (after_the_cut_) return;
    for (std::string_view directory : {"/d", "/e", "/older", "/younger"}) {
      ASSERT_THAT(Mkdir(Backing(directory)), IsOk());
      ASSERT_THAT(WriteFile(Backing(absl::StrCat(directory, "/keep")), "keep"),
                  IsOk());
    }
    syscalls::sync();
    ASSERT_THAT(Start(), IsOk());
    ASSERT_THAT(ListDirectory(Served("/d")), IsOk());
    ASSERT_THAT(ListDirectory(Served("/e")), IsOk());
  }

  // The power cut. A real one does not return, and is not made after a failure,
  // when the state is not the one the test is about.
  absl::Status Cut() {
    if (!CutIsReal()) {
      RETURN_IF_ERROR(backing_disk_->DropWrites());
      return cache_disk_->DropWrites();
    }
    if (HasFailure()) return InternalErrorBuilder() << "no cut after a failure";
    RETURN_IF_ERROR(ArmCut());
    absl::PrintF("%s\n", kCutMarker);
    if (std::fflush(stdout) != 0) {
      return InternalErrorBuilder() << "cannot flush the marker";
    }
    while (true) LogIfFailed(syscalls::pause(), "waiting for the kill");
  }

  // The backing filesystem loses what it writes from now on. At a real cut it
  // has it in memory still, as its journal never commits by the clock.
  absl::Status LoseBackingWrites() {
    if (CutIsReal()) return absl::OkStatus();
    return backing_disk_->DropWrites();
  }

  // dcfs runs over what the disks hold.
  void Recover() {
    if (after_the_cut_) {
      ASSERT_THAT(Start(), IsOk());
      return;
    }
    ASSERT_THAT(mount_->Crash(), IsOk());
    ASSERT_THAT(HealAndStart(), IsOk());
  }

  void ExpectDirtyRowsRecovered() const {
    EXPECT_THAT(mount_->Log(),
                IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  }

  // By names, contents and the access times of the files. dcfs stamps those of
  // directories and symlinks in its cache alone.
  void ExpectServedWithTimes() const {
    ASSERT_THAT(DropCaches(kFaultySource), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> paths, ListTree(Backing("")));
    for (std::string_view path : paths) {
      ASSERT_OK_AND_ASSIGN(struct stat backing, syscalls::stat(path));
      if (!S_ISREG(backing.st_mode)) continue;
      std::string served =
          Served(absl::StripPrefix(path, std::string(Backing(""))));
      ASSERT_OK_AND_ASSIGN(struct stat through_dcfs, syscalls::stat(served));
      EXPECT_EQ(through_dcfs.st_atim.tv_sec, backing.st_atim.tv_sec) << served;
      EXPECT_EQ(through_dcfs.st_atim.tv_nsec, backing.st_atim.tv_nsec)
          << served;
    }
    ExpectServedAsBacking();
  }

  // The number that `sql` counts in the cache, read from a copy of it: the
  // daemon may be held in the middle of a change.
  absl::StatusOr<int64_t> CountInCache(std::string_view sql) const {
    std::string cache = absl::StrCat(kFaultyCache, "/", name_, ".db");
    std::string copy = absl::StrCat(TestTmp(), "/copy.db");
    for (std::string_view suffix : {"", "-wal"}) {
      ASSIGN_OR_RETURN(std::string bytes,
                       ReadFileToString(absl::StrCat(cache, suffix)));
      RETURN_IF_ERROR(WriteFile(absl::StrCat(copy, suffix), bytes));
    }
    sqlite3::ConnectionFactory factory = {.path = copy};
    ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
    ASSIGN_OR_RETURN(sqlite3::Statement count,
                     sqlite3::Statement::Prepare(db, sql));
    RETURN_IF_ERROR(count.Step().status());
    return count.Column<int64_t>(0);
  }

  // The cut while the backing filesystem's freeze holds `change`, which changes
  // the name `name`: only its first phase is durable.
  void CutInPhase2(absl::AnyInvocable<absl::Status()> change,
                   std::string_view name) {
    ASSERT_OK_AND_ASSIGN(pid_t daemon, mount_->Running());
    EXPECT_THAT(OutcomeOfHeldChange(
                    std::string(kFaultySource), daemon, std::move(change),
                    [&]() -> absl::Status {
                      EXPECT_THAT(
                          CountInCache(absl::StrCat(
                              "SELECT count(*) FROM dentries WHERE name = "
                              "CAST('",
                              name, "' AS BLOB) AND state = 'unknown'")),
                          IsOkAndHolds(1));
                      return Cut();
                    }),
                IsOk());
  }

  // Creates `path` and returns with the daemon held between the create on the
  // backing filesystem and its record in the cache, by the freeze of the
  // cache's filesystem that it returns. `lost` says that the backing filesystem
  // loses the create.
  absl::StatusOr<FrozenFilesystem> HoldInPhase3(
      std::string_view path, bool lost,
      std::unique_ptr<HeldChange> absl_nullable &held) {
    ASSIGN_OR_RETURN(pid_t daemon, mount_->Running());
    std::string cache(kFaultyCache);
    std::string source(kFaultySource);
    ASSIGN_OR_RETURN(FrozenFilesystem backing,
                     FrozenFilesystem::Freeze(source));
    ASSIGN_OR_RETURN(held, HeldChange::Start([created = Served(path)] {
                       return WriteFile(created);
                     }));
    RETURN_IF_ERROR(held->AwaitHeld(daemon, source));
    ASSIGN_OR_RETURN(FrozenFilesystem frozen, FrozenFilesystem::Freeze(cache));
    // Now, as a freeze of a btrfs whose disk drops writes makes it read-only.
    if (lost) RETURN_IF_ERROR(LoseBackingWrites());
    RETURN_IF_ERROR(backing.Thaw());
    RETURN_IF_ERROR(held->AwaitHeld(daemon, cache));
    EXPECT_EQ(Lookup(Backing(path)), "ok");
    return frozen;
  }

  // A request that runs a sync point.
  static absl::Status SyncPoint() {
    return RunCommand({"/test/data/testutil", "sync-point",
                       std::string(kFaultyMount), "--", "/bin/stat", "-f",
                       std::string(kFaultyMount)});
  }

  bool after_the_cut_ = TheRealCut().second_boot;
};

// The witness that a cut keeps what was durable and loses the rest.
TEST_F(FaultPowerTest, ACutLosesWhatWasNotSynced) {
  if (!after_the_cut_) {
    // Dropped writes come before the changes, a real cut after them.
    if (!CutIsReal()) ASSERT_THAT(Cut(), IsOk());
    ASSERT_THAT(WriteFile(Backing("/unsynced")), IsOk());
    ASSERT_THAT(WriteFile(Served("/d/before")), IsOk());
    ASSERT_THAT(Cut(), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("")), "d e older younger");
  EXPECT_EQ(Names(Backing("/d")), "keep");
  ExpectServedWithTimes();
}

TEST_F(FaultPowerTest, ACreateCutInPhase2IsLost) {
  if (!after_the_cut_) {
    ASSERT_NO_FATAL_FAILURE(
        CutInPhase2([] { return WriteFile(Served("/d/new")); }, "new"));
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep");
  ExpectDirtyRowsRecovered();
  ExpectServedWithTimes();
}

TEST_F(FaultPowerTest, AnUnlinkCutInPhase2IsLost) {
  if (!after_the_cut_) {
    ASSERT_NO_FATAL_FAILURE(CutInPhase2(
        [] { return BackingUnlinkat(DirFd::kCwd, Served("/d/keep"), 0); },
        "keep"));
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep");
  ExpectDirtyRowsRecovered();
  EXPECT_EQ(Lookup(Served("/d/keep")), "ok");
  ExpectServedWithTimes();
}

TEST_F(FaultPowerTest, ARenameCutInPhase2IsLost) {
  if (!after_the_cut_) {
    ASSERT_NO_FATAL_FAILURE(CutInPhase2(
        [] { return syscalls::rename(Served("/d/keep"), Served("/d/moved")); },
        "keep"));
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep");
  ExpectDirtyRowsRecovered();
  EXPECT_EQ(Names(Served("/d")), "keep");
  ExpectServedWithTimes();
}

TEST_F(FaultPowerTest, ADurableCreateCutInPhase3IsServed) {
  if (!after_the_cut_) {
    std::unique_ptr<HeldChange> held;
    ASSERT_OK_AND_ASSIGN(FrozenFilesystem cache,
                         HoldInPhase3("/d/new", /*lost=*/false, held));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor source,
        BackingOpenat(DirFd::kCwd, kFaultySource, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(source), IsOk());
    ASSERT_THAT(Cut(), IsOk());
    ASSERT_THAT(cache.Thaw(), IsOk());
    EXPECT_THAT(held->Outcome(), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep new");
  ExpectDirtyRowsRecovered();
  EXPECT_EQ(Names(Served("/d")), "keep new");
  ExpectServedWithTimes();
}

// The daemon dies in phase 3, so the next run records the new name from a
// listing. That row must be dirty from the start: the cut then loses the
// create, and a handle of it must not reach a row of an object that is gone.
TEST_F(FaultPowerTest, ARowRecordedAfterACrashIsDirty) {
  // On the disk that no cut touches.
  std::string saved = absl::StrCat(TestTmp(), "/handle");
  if (!after_the_cut_) {
    std::unique_ptr<HeldChange> held;
    ASSERT_OK_AND_ASSIGN(FrozenFilesystem cache,
                         HoldInPhase3("/d/new", /*lost=*/true, held));
    // It dies once the freeze lets it go, before it commits.
    ASSERT_THAT(mount_->Kill(), IsOk());
    ASSERT_THAT(cache.Thaw(), IsOk());
    ASSERT_THAT(mount_->Crash(), IsOk());
    EXPECT_THAT(held->Outcome(), IsOk());
    ASSERT_THAT(Start(), IsOk());
    EXPECT_THAT(CountInCache("SELECT count(*) FROM dentries WHERE name = "
                             "CAST('new' AS BLOB) AND state = 'present' AND "
                             "inode IN (SELECT inode FROM dirty)"),
                IsOkAndHolds(1));
    ASSERT_OK_AND_ASSIGN(ExportedHandle handle,
                         ExportedHandle::Of(Served("/d/new")));
    ASSERT_THAT(WriteFile(saved), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor kept,
                         BackingOpenat(DirFd::kCwd, saved, O_RDWR));
    ASSERT_THAT(BackingWrite(kept, &handle, sizeof(handle)),
                IsOkAndHolds(sizeof(handle)));
    ASSERT_THAT(BackingSyncfs(kept), IsOk());
    // Its phase 1 is a durable commit, and takes that row to the disk.
    ASSERT_THAT(WriteFile(Served("/e/other")), IsOk());
    ASSERT_THAT(Cut(), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep");
  ExportedHandle handle;
  ASSERT_OK_AND_ASSIGN(FileDescriptor kept,
                       BackingOpenat(DirFd::kCwd, saved, O_RDONLY));
  ASSERT_THAT(BackingRead(kept, &handle, sizeof(handle)),
              IsOkAndHolds(sizeof(handle)));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount,
      BackingOpenat(DirFd::kCwd, kFaultyMount, O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(
      Outcome(BackingOpenByHandleAt(mount, handle.get(), O_PATH).status()),
      "ESTALE");
  ExpectServedWithTimes();
}

// "Cache ahead", the case the dirty rows are for. The second create's phase 1
// is a durable commit, which takes the first one's phase 3 to the cache's disk.
TEST_F(FaultPowerTest, CreatesThatOnlyTheCacheHasAreNotServed) {
  if (!after_the_cut_) {
    ASSERT_THAT(LoseBackingWrites(), IsOk());
    ASSERT_THAT(WriteFile(Served("/d/first")), IsOk());
    ASSERT_THAT(WriteFile(Served("/e/second")), IsOk());
    ASSERT_THAT(Cut(), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep");
  EXPECT_EQ(Names(Backing("/e")), "keep");
  // Both parents.
  EXPECT_THAT(
      mount_->Log(),
      IsOkAndHolds(ContainsRegex("recovered ([2-9]|[1-9][0-9]+) dirty")));
  EXPECT_EQ(Lookup(Served("/d/first")), "ENOENT");
  EXPECT_EQ(Lookup(Served("/e/second")), "ENOENT");
  ExpectServedWithTimes();
}

// The same for the access time of a read, which dcfs records at the release.
TEST_F(FaultPowerTest, AnAccessTimeThatOnlyTheCacheHasIsNotServed) {
  if (!after_the_cut_) {
    constexpr std::array<struct timespec, 2> kTimes = {
        {{.tv_sec = kOldTime, .tv_nsec = 0},
         {.tv_sec = kOldTime - 1, .tv_nsec = 0}}};
    ASSERT_THAT(
        BackingUtimensat(DirFd::kCwd, Served("/d/keep"), kTimes.data(), 0),
        IsOk());
    ASSERT_THAT(SyncPoint(), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat before,
                         syscalls::stat(Backing("/d/keep")));
    ASSERT_EQ(before.st_atim.tv_sec, kOldTime);
    ASSERT_THAT(LoseBackingWrites(), IsOk());
    ASSERT_THAT(ReadFileToString(Served("/d/keep")), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat after, syscalls::stat(Served("/d/keep")));
    EXPECT_NE(after.st_atim.tv_sec, kOldTime) << "the read moved no time";
    // Its phase 1 is a durable commit, and takes that time to the disk.
    ASSERT_THAT(WriteFile(Served("/e/other")), IsOk());
    ASSERT_THAT(Cut(), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  ASSERT_OK_AND_ASSIGN(struct stat backing, syscalls::stat(Backing("/d/keep")));
  EXPECT_EQ(backing.st_atim.tv_sec, kOldTime) << "the disk kept the read's";
  ExpectDirtyRowsRecovered();
  ExpectServedWithTimes();
}

// The backing filesystem is synced, and the cache still has the dirty rows. On
// ext4 a sync point clears none (they wait for a later change to prove its
// commit), so there it is over at the cut, and nothing holds it.
TEST_F(FaultPowerTest, ASyncPointCutBeforeItClearsTheRowsKeepsThem) {
  if (!after_the_cut_) {
    ASSERT_THAT(WriteFile(Served("/d/new")), IsOk());
    // Its RELEASE is served before the freeze: a request after it.
    ASSERT_THAT(syscalls::statfs(kFaultyMount), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t daemon, mount_->Running());
    if (fstype_ == "ext4") {
      ASSERT_THAT(SyncPoint(), IsOk());
      ASSERT_THAT(Cut(), IsOk());
    } else {
      ASSERT_THAT(OutcomeOfHeldChange(std::string(kFaultyCache), daemon,
                                      SyncPoint, [this] { return Cut(); }),
                  IsOk());
    }
  }
  ASSERT_NO_FATAL_FAILURE(Recover());
  EXPECT_EQ(Names(Backing("/d")), "keep new");
  ExpectDirtyRowsRecovered();
  ExpectServedWithTimes();
}

// A sync point also makes the cache durable, so a cut loses no listing that is
// older than the last one. The cache's journal never commits by the clock, so
// the younger listing, which nothing synced, is lost: the witness.
class FaultPowerListingTest : public FaultPowerTest {
 protected:
  // `dirty` says that a changed directory waits for the sync point.
  void CutAfterASyncPointBetweenListings(bool dirty) {
    constexpr int kPeriodSeconds = 60;
    // testutil sync-point's: dcfs syncs an object, or ends the sync point,
    // after each request.
    constexpr int kRequestsToEnd = 256;
    ASSERT_THAT(WriteFile("/proc/sys/vm/dirty_writeback_centisecs",
                          absl::StrCat(kPeriodSeconds, "00")),
                IsOk());
    if (dirty) ASSERT_THAT(WriteFile(Served("/d/new")), IsOk());
    ASSERT_THAT(ListDirectory(Served("/older")), IsOk());
    // dcfs reads the real-time clock: on past the period and the age at which
    // a row is due, a day.
    ASSERT_OK_AND_ASSIGN(struct timespec now,
                         syscalls::clock_gettime(CLOCK_REALTIME));
    constexpr time_t kDay = 86400;
    ASSERT_THAT(
        RunCommand({"/bin/date", "-s",
                    absl::StrCat("@", now.tv_sec + kDay + kPeriodSeconds + 1)}),
        IsOk());
    for (int i = 0; i < kRequestsToEnd; ++i) {
      ASSERT_THAT(syscalls::statfs(kFaultyMount), IsOk());
    }
    // (On ext4 a row waits for a later change.)
    if (fstype_ != "ext4") {
      EXPECT_THAT(CountInCache("SELECT count(*) FROM dirty"), IsOkAndHolds(0));
    }
    ASSERT_THAT(ListDirectory(Served("/younger")), IsOk());
    ASSERT_THAT(Cut(), IsOk());
  }

  // Whether the cache has the whole listing of `directory`: 1 or 0.
  absl::StatusOr<int64_t> Listed(std::string_view directory) const {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(Backing(directory)));
    return CountInCache(absl::StrCat(
        "SELECT count(*) FROM directories WHERE children_complete = 1 AND "
        "inode = (SELECT id FROM inodes WHERE backing_ino = ",
        st.st_ino, ")"));
  }

  void ExpectTheOlderListingAlone() {
    ASSERT_NO_FATAL_FAILURE(Recover());
    EXPECT_THAT(Listed("/older"), IsOkAndHolds(1));
    EXPECT_THAT(Listed("/younger"), IsOkAndHolds(0));
    ExpectServedWithTimes();
  }
};

TEST_F(FaultPowerListingTest, ASyncPointOfAChangeKeepsTheListingsBeforeIt) {
  if (!after_the_cut_) {
    ASSERT_NO_FATAL_FAILURE(CutAfterASyncPointBetweenListings(/*dirty=*/true));
  }
  ExpectTheOlderListingAlone();
}

TEST_F(FaultPowerListingTest, ASyncPointOfNoChangeKeepsTheListingsBeforeIt) {
  if (!after_the_cut_) {
    ASSERT_NO_FATAL_FAILURE(CutAfterASyncPointBetweenListings(/*dirty=*/false));
  }
  ExpectTheOlderListingAlone();
}

// What the comparison does not see, every test above passes for the wrong
// reason: here only the backing filesystem has each change.
TEST_F(FaultPowerTest, TheComparisonSeesAChangeBehindDcfs) {
  constexpr mode_t kChanged = 0600;
  constexpr mode_t kBefore = 0644;
  std::string keep = Backing("/d/keep");
  std::string added = Backing("/d/added");
  ASSERT_THAT(syscalls::stat(Served("/d/keep")), IsOk());
  ASSERT_THAT(CompareTrees(Backing(""), kFaultyMount), IsOk());

  ASSERT_THAT(WriteFile(added), IsOk());
  EXPECT_THAT(CompareTrees(Backing(""), kFaultyMount), Not(IsOk())) << "name";
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, added, 0), IsOk());

  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, keep, kChanged, 0), IsOk());
  EXPECT_THAT(CompareTrees(Backing(""), kFaultyMount), Not(IsOk())) << "mode";
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, keep, kBefore, 0), IsOk());

  ASSERT_THAT(
      BackingLinkat(DirFd::kCwd, keep, DirFd::kCwd, Backing("/e/link"), 0),
      IsOk());
  EXPECT_THAT(CompareTrees(Backing("/d"), Served("/d")), Not(IsOk()))
      << "link count";
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  if (dcfs::CutIsReal()) {
    GTEST_FLAG_SET(filter, absl::StrCat("*.", dcfs::TheRealCut().test));
  }
  return RUN_ALL_TESTS();
}
