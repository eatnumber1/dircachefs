// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing filesystem crashes at one instant while dcfs runs over it
// (docs/design.md, "A power loss or kernel crash" and "Sync points"):
// FS_IOC_SHUTDOWN, xfstests' godown, after which the filesystem refuses every
// operation until it is mounted again. dcfs serves nothing that it did not
// serve before, changes fail, and the dirty rows outlive the run: no sync point
// over the crashed filesystem clears them, and a stop keeps them. Once the
// filesystem is mounted again, a restarted dcfs serves what it holds.
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
// NOLINTNEXTLINE(modernize-deprecated-headers): <csignal> lacks SIGTERM.
#include <signal.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/mountinfo.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::ContainsRegex;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::IsSubsetOf;
using ::testing::Ne;
using ::testing::Not;

constexpr std::string_view kKeep = "keep\n";

// The entries' paths, or none where the directory cannot be listed.
std::vector<std::string> ServedNames(const std::string &directory) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(directory);
  std::vector<std::string> all;
  if (!names.ok()) {
    LOG(INFO) << directory << ": " << names.status();
    return all;
  }
  for (const std::string &name : *names) {
    all.push_back(absl::StrCat(directory, "/", name));
  }
  return all;
}

// Whether the filesystem at `mount_point` went read-only by itself: its
// superblock is, under a mount that is not. ext4 says "emergency_ro".
absl::StatusOr<bool> ForcedReadOnly(std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::string mounts, ReadProcFile("/proc/self/mountinfo"));
  for (std::string_view text : absl::StrSplit(mounts, '\n')) {
    std::optional<MountinfoLine> line = ParseMountinfoLine(text);
    if (!line.has_value() || line->mount_point != mount_point) continue;
    std::vector<std::string_view> mount =
        absl::StrSplit(line->mount_options, ',');
    std::vector<std::string_view> superblock =
        absl::StrSplit(line->superblock_options, ',');
    return !absl::c_linear_search(mount, "ro") &&
           (absl::c_linear_search(superblock, "ro") ||
            absl::c_linear_search(superblock, "emergency_ro"));
  }
  return NotFoundErrorBuilder() << "no mount at " << mount_point;
}

// The outcome of an fsync of the directory `path`.
std::string FsyncOutcome(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
  return Outcome(fd.ok() ? BackingFsync(*fd) : fd.status());
}

class FaultShutdownTest : public FaultyDisksTest {
 protected:
  FaultShutdownTest() : FaultyDisksTest(DCFS_BACKING_FSTYPE) {}

  // Four directories of one file each, all durable and all served.
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultyDisksTest::SetUp());
    for (std::string_view directory : {"/a", "/b", "/c", "/d"}) {
      ASSERT_THAT(Mkdir(Backing(directory)), IsOk());
      ASSERT_THAT(WriteFile(Backing(absl::StrCat(directory, "/keep")), kKeep),
                  IsOk());
    }
    syscalls::sync();
    ASSERT_THAT(Start(), IsOk());
    ASSERT_THAT(ListTree(kFaultyMount), IsOk());
  }

  // The crash, with what `flag` says made durable first: kShutdownNologflush is
  // nothing. btrfs has the ioctl for every build from Linux 7.1; before that
  // the crash is a dead disk, which makes nothing durable either. btrfs meets
  // it at the next commit, then refuses changes and still reads what it has in
  // memory.
  absl::Status CrashBacking(uint32_t flag) {
    ASSIGN_OR_RETURN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, kFaultySource, O_RDONLY | O_DIRECTORY));
    absl::Status stopped = BackingIoctl<kFsIocShutdown>(root, &flag).status();
    if (fstype_ != "btrfs" || StatusToErrno(stopped) != ENOTTY) return stopped;
    dead_disk_ = true;
    return backing_disk_->Kill();
  }

  // The crashed filesystem refuses a create of its own.
  void ExpectCrashed() const {
    if (dead_disk_) CommitAJournal(kFaultySource);
    EXPECT_THAT(Outcome(WriteFile(Backing("/probe"))), Ne("ok"));
  }

  // Every name that dcfs serves.
  static std::vector<std::string> AllNames() {
    std::vector<std::string> all = ServedNames(std::string(kFaultyMount));
    for (std::string_view directory : {"/a", "/b", "/c", "/d"}) {
      for (std::string &name : ServedNames(Served(directory))) {
        all.push_back(std::move(name));
      }
    }
    return all;
  }

  // A SIGTERM: the run ends with no sync, and leaves its mount, dead.
  void Stop() {
    ASSERT_OK_AND_ASSIGN(pid_t pid, mount_->Running());
    ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
    ASSERT_OK_AND_ASSIGN(int status, mount_->Reap());
    LOG(INFO) << "the stopped daemon's wait status: " << status;
    EXPECT_THAT(syscalls::statfs(kFaultyMount).status(), Not(IsOk()));
    ASSERT_THAT(BackingUmount2(kFaultyMount, MNT_DETACH), IsOk());
  }

  // Reading a file reads the backing filesystem.
  void ExpectReadFailsOrIsRight() const {
    absl::StatusOr<std::string> read = ReadFileToString(Served("/d/keep"));
    if (dead_disk_ && read.ok()) {
      EXPECT_EQ(*read, kKeep);
    } else {
      EXPECT_THAT(read, Not(IsOk()));
    }
  }

  // A start over the crashed filesystem, before it is mounted again. xfs fails
  // the open of the source, and a filesystem that went read-only by itself is
  // refused, as btrfs over a dead disk. A run over another serves none but
  // `before`, and what it reads from the filesystem's memory must not outlive
  // it.
  void StartWithoutARemount(const std::vector<std::string> &before) {
    ASSERT_OK_AND_ASSIGN(bool forced, ForcedReadOnly(kFaultySource));
    absl::Status started = Start();
    LOG(INFO) << "a start with no remount: " << started;
    bool serves = started.ok();
    EXPECT_EQ(serves, fstype_ != "xfs" && !forced);
    if (!serves) return;
    EXPECT_THAT(AllNames(), IsSubsetOf(before));
    EXPECT_THAT(Outcome(WriteFile(Served("/b/new"))), Ne("ok"));
    ASSERT_NO_FATAL_FAILURE(Stop());
  }

  // Whether this ext4 stops on an error with no mark in mountinfo: Linux 6.12
  // stopped setting SB_RDONLY (d3476f3dad4a), and 6.15 shows emergency_ro
  // (6b76715d5e41).
  absl::StatusOr<bool> StopsUnmarked() const {
    ASSIGN_OR_RETURN(bool marks, KernelIsAtLeast(6, 15));
    return fstype_ == "ext4" && !marks;
  }

  // A sync point of a run started over the filesystem that failed, whose own
  // fsyncs gave `native`.
  void ExpectNoSyncPointSucceeds(const std::vector<std::string> &native) {
    LOG(INFO) << RunCommand({"/test/data/testutil", "sync-point",
                             std::string(kFaultyMount), "--", "/bin/touch",
                             Served("/w")});
    ASSERT_OK_AND_ASSIGN(bool syncfs_fails, KernelIsAtLeast(6, 13));
    if (fstype_ != "ext4" || syncfs_fails) return;
    // The fsync that commits is refused for the stop, not for the write error
    // before it, which is told once.
    EXPECT_THAT(native, Each("EIO"));
    EXPECT_THAT(mount_->Log(),
                IsOkAndHolds(ContainsRegex(
                    "periodic sync of.* fsync: Input/output error")));
  }

  // Set by the first crash.
  bool dead_disk_ = false;
};

struct Flavour {
  std::string name;
  uint32_t flag;
  bool keeps;  // what was not synced
};

class FaultShutdownFlavourTest : public FaultShutdownTest,
                                 public ::testing::WithParamInterface<Flavour> {
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Flavours, FaultShutdownFlavourTest,
    ::testing::Values(Flavour{"Default", kShutdownDefault, true},
                      Flavour{"Logflush", kShutdownLogflush, true},
                      Flavour{"Nologflush", kShutdownNologflush, false}),
    [](const ::testing::TestParamInfo<Flavour> &flavour) {
      return flavour.param.name;
    });

// Changes that were done and not synced, and one that waits in its phase 1.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FaultShutdownFlavourTest, DirtyRowsOutliveACrash) {
  ASSERT_THAT(WriteFile(Served("/a/done"), "made\n"), IsOk());
  ASSERT_THAT(Mkdir(Served("/a/dir")), IsOk());
  ASSERT_THAT(syscalls::rename(Served("/b/keep"), Served("/b/moved")), IsOk());
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  ASSERT_THAT(BackingSetxattr(Served("/b/moved"), "user.k", kValue, 0), IsOk());
  ASSERT_EQ(Names(Backing("/a")), "dir done keep");
  ASSERT_EQ(Names(Backing("/b")), "moved");
  std::vector<std::string> before = AllNames();

  ASSERT_OK_AND_ASSIGN(pid_t pid, mount_->Running());
  EXPECT_THAT(OutcomeOfHeldChange(
                  std::string(kFaultyCache), pid,
                  [] { return WriteFile(Served("/c/held")); },
                  [this]() -> absl::Status {
                    RETURN_IF_ERROR(CrashBacking(GetParam().flag));
                    ExpectCrashed();
                    return absl::OkStatus();
                  }),
              IsOkAndHolds(Ne("ok")));
  EXPECT_THAT(mount_->Alive(), IsOk());
  EXPECT_THAT(Outcome(WriteFile(Served("/c/after"))), Ne("ok"));
  EXPECT_THAT(Outcome(Mkdir(Served("/a/newdir"))), Ne("ok"));
  ExpectReadFailsOrIsRight();
  // The attributes of a clean row may still be served.
  absl::StatusOr<struct stat> clean = syscalls::stat(Served("/d/keep"));
  if (clean.ok()) {
    EXPECT_EQ(clean->st_size, kKeep.size());
  } else {
    EXPECT_EQ(StatusToErrno(clean.status()), EIO);
  }
  EXPECT_THAT(AllNames(), IsSubsetOf(before));
  EXPECT_THAT(mount_->Alive(), IsOk());

  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  ExpectServedAsBacking();
  EXPECT_EQ(Names(Backing("/c")), "keep");
  bool kept = GetParam().keeps && !dead_disk_;
  EXPECT_EQ(Names(Backing("/a")), kept ? "dir done keep" : "keep");
  EXPECT_EQ(Names(Backing("/b")), kept ? "moved" : "keep");
  EXPECT_THAT(WriteFile(Served("/c/healed")), IsOk());
  EXPECT_EQ(Lookup(Backing("/c/healed")), "ok");
  EXPECT_EQ(Lookup(Served("/c/healed")), "ok");
}

TEST_F(FaultShutdownTest, ACreateThatWaitsInPhase2IsLost) {
  if (fstype_ == "xfs") {
    GTEST_SKIP() << "a shut-down xfs refuses FITHAW (EIO, Linux 6.18) and "
                    "stays frozen: a create held by the freeze never returns";
  }
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount_->Running());
  ASSERT_OK_AND_ASSIGN(
      std::string held,
      OutcomeOfHeldChange(
          std::string(kFaultySource), pid,
          [] { return WriteFile(Served("/c/held")); },
          [this] { return CrashBacking(kShutdownNologflush); }));
  ExpectCrashed();
  // A dead disk fails a create only once btrfs writes, so there it may have
  // happened in memory.
  if (!dead_disk_) EXPECT_NE(held, "ok");
  EXPECT_THAT(mount_->Alive(), IsOk());
  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_THAT(HealAndStart(), IsOk());
  ExpectServedAsBacking();
  EXPECT_EQ(Names(Backing("/c")), "keep");
}

TEST_F(FaultShutdownTest, AnIdleRunSurvivesACrash) {
  ExpectServedAsBacking();
  std::vector<std::string> before = AllNames();
  ASSERT_THAT(CrashBacking(kShutdownNologflush), IsOk());
  ExpectCrashed();
  EXPECT_THAT(Outcome(WriteFile(Served("/a/new"))), Ne("ok"));
  ExpectReadFailsOrIsRight();
  EXPECT_THAT(AllNames(), IsSubsetOf(before));
  EXPECT_THAT(mount_->Alive(), IsOk());
  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_NO_FATAL_FAILURE(StartWithoutARemount(before));

  ASSERT_THAT(HealAndStart(), IsOk());
  ExpectServedAsBacking();
  EXPECT_THAT(WriteFile(Served("/a/healed")), IsOk());
  EXPECT_EQ(Lookup(Backing("/a/healed")), "ok");
  // The comparison sees a name that dcfs does not know of.
  ASSERT_EQ(Names(Served("/d")), "keep");
  ASSERT_THAT(WriteFile(Backing("/d/behind-its-back")), IsOk());
  EXPECT_THAT(CompareTrees(Backing(""), kFaultyMount), Not(IsOk()));
}

// The recovery reads a directory again from the backing filesystem, whose
// change is not durable. Its rows stay dirty until a sync point, so the start
// after the crash forgets what that one read.
TEST_F(FaultShutdownTest, WhatARecoveryReadIsForgottenAfterACrash) {
  ASSERT_THAT(WriteFile(Served("/a/x")), IsOk());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  ASSERT_EQ(Names(Served("/a")), "keep x");
  ASSERT_THAT(CrashBacking(kShutdownNologflush), IsOk());
  ExpectCrashed();
  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  EXPECT_EQ(Names(Backing("/a")), "keep") << "the crash lost nothing";
  ExpectServedAsBacking();
}

TEST_F(FaultShutdownTest, AStartWithNoRemountKeepsTheDirtyRows) {
  ASSERT_THAT(WriteFile(Served("/a/y")), IsOk());
  std::vector<std::string> before = AllNames();
  ASSERT_THAT(CrashBacking(kShutdownNologflush), IsOk());
  ExpectCrashed();
  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_NO_FATAL_FAILURE(StartWithoutARemount(before));
  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  EXPECT_EQ(Names(Backing("/a")), "keep") << "the crash lost nothing";
  ExpectServedAsBacking();
}

// The filesystem goes read-only by itself when its disk fails writes (xfs shuts
// down instead). A syncfs of a read-only filesystem succeeds and a write error
// is told once per open file, so a sync point after the first must not take
// that for success. A start is refused, as the filesystem's memory may hold
// what its disk never gets.
TEST_F(FaultShutdownTest, NoSyncPointClearsTheRowsOfAFilesystemGoneReadOnly) {
  auto sync_point_at_a_listing = [] {
    return RunCommand({"/test/data/testutil", "sync-point",
                       std::string(kFaultyMount), "--", "/bin/ls",
                       Served("/a")});
  };
  // A directory: a file's RELEASE could run a sync point before the disk fails.
  ASSERT_THAT(Mkdir(Served("/a/z")), IsOk());
  ASSERT_THAT(backing_disk_->ErrorWrites(), IsOk());
  CommitAJournal(kFaultySource);
  EXPECT_THAT(Outcome(WriteFile(Backing("/probe"))), Ne("ok"));
  // After a failed sync point the next waits for a new dirty row, which the
  // create's phase 1 makes.
  LOG(INFO) << "first: " << sync_point_at_a_listing();
  EXPECT_THAT(Outcome(WriteFile(Served("/a/y"))), Ne("ok"));
  LOG(INFO) << "second: " << sync_point_at_a_listing();
  if (fstype_ == "btrfs") {
    EXPECT_THAT(mount_->Log(), IsOkAndHolds(ContainsRegex(
                                   "sync of the backing filesystems failed.*"
                                   "BTRFS_IOC_START_SYNC: Read-only")));
  }
  ASSERT_NO_FATAL_FAILURE(Stop());

  ASSERT_OK_AND_ASSIGN(bool unmarked, StopsUnmarked());
  ASSERT_OK_AND_ASSIGN(bool forced, ForcedReadOnly(kFaultySource));
  if (fstype_ != "xfs") EXPECT_EQ(forced, !unmarked);
  std::vector<std::string> native = {FsyncOutcome(kFaultySource),
                                     FsyncOutcome(kFaultySource)};
  absl::Status started = Start();
  LOG(INFO) << "a start with no remount: " << started;
  if (forced) {
    EXPECT_THAT(
        started,
        StatusIs(
            _, HasSubstr("superblock is read-only under a read-write mount")));
  }
  bool serves = started.ok();
  EXPECT_EQ(serves, unmarked);
  if (serves) {
    ASSERT_NO_FATAL_FAILURE(ExpectNoSyncPointSucceeds(native));
    ASSERT_NO_FATAL_FAILURE(Stop());
  }

  ASSERT_THAT(HealAndStart(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex(std::string(kRecovered))));
  EXPECT_EQ(Names(Backing("/a")), "keep") << "the disk lost nothing";
  EXPECT_EQ(Lookup(Served("/a/z")), "ENOENT");
  ExpectServedAsBacking();
}

}  // namespace
}  // namespace dcfs
