// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The T3 crash cases of docs/plan/notes/p6-rename-tests-design-2026-10-31.md
// (model cell RenameCrashAtomic): a power cut while dcfs is held at a point of
// a cross-directory rename or exchange, then a restart. After the recovery the
// served tree must be the backing filesystem's.
//
// The daemon is //dcfs:main_static_hold (dcfs/testonly/hold_hooks.cc): armed,
// it reports each cache-database write and each backing rename on a FIFO and
// waits on another for the test to let it go on. The test therefore knows
// exactly where the daemon is, without polling, and cuts the power there.

#include <fcntl.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for RENAME_EXCHANGE in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

// Two disks, not one filesystem for both: the sync before the cut of the
// "after" case would then make the cache durable too, and the test would no
// longer notice a phase 1 that is lost (BeginMutation committing at kNormal
// survives; measured 2026-11-08). The disks sit behind the virtio-scsi
// controller (guest/init links them by LUN), so the guest keeps the slot of the
// coverage disk.
constexpr std::string_view kBackingDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kCacheDisk = "/dev/dcfs-scsi/sdd";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kCacheDir = "/cache";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kHoldDir = "/tmp/hold";
constexpr mode_t kFifoMode = 0600;

// Where the held daemon stops.
enum class HoldPoint {
  // Before the backing rename: phase 2 has not happened, phase 1 is durable.
  kBeforeBackingRename,
  // After it, in the first cache write of phase 3.
  kAfterBackingRename,
};

// What the first name of an exchange, a file, changes places with.
enum class Partner { kFile, kDirectory };

absl::Status MountExt4(const FaultDisk &disk, std::string_view dir) {
  // Exists after a first run or in the guest's rootfs.
  RETURN_IF_ERROR(OkIfErrno(Mkdir(dir), EEXIST));
  return BackingMount(disk.Path().c_str(), dir, "ext4", 0, nullptr);
}

absl::Status SyncFilesystem(std::string_view dir) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingSyncfs(fd);
}

bool Exists(std::string_view path) {
  return BackingFstatat(DirFd::kCwd, path, 0).ok();
}

absl::StatusOr<ino_t> InodeOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path, 0));
  return st.st_ino;
}

// What CompareTrees leaves out and an exchange changes: which object has the
// name, and the times of that object.
absl::StatusOr<std::string> InodeAndTimes(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path, 0));
  return absl::StrCat("inode ", st.st_ino, ", mtime ", st.st_mtim.tv_sec, " s ",
                      st.st_mtim.tv_nsec, " ns, ctime ", st.st_ctim.tv_sec,
                      " s ", st.st_ctim.tv_nsec, " ns");
}

std::string HoldFile(std::string_view leaf) {
  return absl::StrCat(kHoldDir, "/", leaf);
}

class RenameCrashTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(backing_, FaultDisk::Wrap("fbacking", kBackingDisk));
    ASSERT_OK_AND_ASSIGN(cache_, FaultDisk::Wrap("fcache", kCacheDisk));
    ASSERT_THAT(MountExt4(*backing_, kSrc), IsOk());
    ASSERT_THAT(MountExt4(*cache_, kCacheDir), IsOk());

    // The guest has /mnt; a second test finds the hold directory of the first.
    ASSERT_THAT(OkIfErrno(Mkdir(kMnt), EEXIST), IsOk());
    ASSERT_THAT(OkIfErrno(Mkdir(kHoldDir), EEXIST), IsOk());
    for (std::string_view leaf : {"armed", "event", "gate"}) {
      // ENOENT on the first case or when an earlier case left it unarmed.
      ASSERT_THAT(
          OkIfErrno(BackingUnlinkat(DirFd::kCwd, HoldFile(leaf), 0), ENOENT),
          IsOk());
    }
    for (std::string_view leaf : {"event", "gate"}) {
      ASSERT_THAT(
          BackingMknodat(DirFd::kCwd, HoldFile(leaf), S_IFIFO | kFifoMode, 0),
          IsOk());
    }

    // O_RDWR, so that neither open waits for the daemon and the FIFO never
    // reports EOF while the test is here.
    ASSERT_OK_AND_ASSIGN(event_,
                         BackingOpenat(DirFd::kCwd, HoldFile("event"), O_RDWR));
    ASSERT_OK_AND_ASSIGN(gate_,
                         BackingOpenat(DirFd::kCwd, HoldFile("gate"), O_RDWR));

    // The daemon inherits these; the test has no other thread yet.
    ASSERT_THAT(syscalls::setenv("DCFS_HOLD_DIR", kHoldDir, /*overwrite=*/true),
                IsOk());
    ASSERT_THAT(syscalls::setenv("DCFS_HOLD_CACHE_PREFIX", kCacheDir,
                                 /*overwrite=*/true),
                IsOk());
  }

  void TearDown() override {
    // Plain unmounts, as in RecoverAndCompare: the disks are removed after
    // them, and a lazy unmount would leave them busy. Failing here is a
    // failure of the test, not a cleanup to ignore.
    mount_.reset();
    // EINVAL when ~DaemonMount() or Crash() already unmounted kMnt (or SetUp
    // failed before starting a daemon).
    EXPECT_THAT(OkIfErrno(BackingUmount2(kMnt, MNT_DETACH), EINVAL), IsOk());
    EXPECT_THAT(BackingUmount2(kSrc, 0), IsOk());
    EXPECT_THAT(BackingUmount2(kCacheDir, 0), IsOk());
  }

  // The cache database of a case is its own, kept across the restart.
  absl::Status StartDaemon(std::string_view tag) {
    tag_ = std::string(tag);
    return RestartDaemon();
  }

  absl::Status RestartDaemon() {
    ASSIGN_OR_RETURN(
        mount_, StartDcfsMount(
                    {.source = std::string(kSrc),
                     .mountpoint = std::string(kMnt),
                     .cache_db = absl::StrCat(kCacheDir, "/", tag_, ".db")}));
    return absl::OkStatus();
  }

  // Runs `operation` against the mount in a thread, with the daemon armed,
  // until the daemon is held at `where`; then cuts the power of both disks and
  // kills the daemon. The thread's operation fails once the mount is gone.
  // `has_renamed` says whether the backing filesystem has done the rename.
  void CutDuring(HoldPoint where, absl::FunctionRef<bool()> has_renamed,
                 absl::FunctionRef<void()> operation) {
    ASSERT_THAT(WriteFile(HoldFile("armed")), IsOk());
    // 'E' on the event FIFO says that the operation ended: a daemon that
    // died before the hold point would otherwise leave the loop below
    // reading for ever.
    std::thread operating([this, operation] {
      operation();
      char ended = 'E';
      EXPECT_THAT(BackingWrite(event_, &ended, 1), IsOkAndHolds(1));
    });

    // Every way out of here, a failed ASSERT included, kills the daemon (the
    // operation's rename is stuck in the mount until then) and joins the
    // thread: a joinable thread's destructor terminates the test binary.
    bool crashed = false;
    absl::Cleanup stop = [this, &operating, &crashed] {
      if (!crashed) EXPECT_THAT(mount_->Crash(), IsOk());
      operating.join();
    };

    for (;;) {
      char reported = 0;
      ASSERT_OK_AND_ASSIGN(size_t n, BackingRead(event_, &reported, 1));
      ASSERT_EQ(n, 1U);
      if (reported == 'E') {
        absl::StatusOr<std::string> log = mount_->Log();
        FAIL() << "the operation ended, so the daemon did not reach the hold "
                  "point; its log: "
               << (log.ok() ? *log
                            : absl::StrCat("(unreadable: ", log.status(), ")"));
      }
      bool renamed = has_renamed();
      if (where == HoldPoint::kBeforeBackingRename && reported == 'R') break;
      if (where == HoldPoint::kAfterBackingRename && reported == 'W' &&
          renamed) {
        break;
      }
      char go = 'g';
      ASSERT_THAT(BackingWrite(gate_, &go, 1).status(), IsOk());
    }

    if (where == HoldPoint::kAfterBackingRename) {
      // The power fails after the backing filesystem's journal committed the
      // rename (it may at any time): the cache's phase 1 is the only thing
      // that lets the restart see the rename.
      ASSERT_THAT(SyncFilesystem(kSrc), IsOk());
    }

    ASSERT_THAT(cache_->DropWrites(), IsOk());
    ASSERT_THAT(backing_->DropWrites(), IsOk());
    ASSERT_THAT(mount_->Crash(), IsOk());
    crashed = true;
  }

  // The restart: the disks keep only what reached them, the daemon starts
  // again unarmed.
  void Recover() {
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, HoldFile("armed"), 0), IsOk());
    // Plain unmounts: a lazy one would leave the old in-memory filesystem
    // alive if anything still held it, and the remount would find the state
    // from before the cut, so a lost phase 1 could look present.
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    ASSERT_THAT(BackingUmount2(kCacheDir, 0), IsOk());
    ASSERT_THAT(backing_->Heal(), IsOk());
    ASSERT_THAT(cache_->Heal(), IsOk());
    ASSERT_THAT(MountExt4(*backing_, kSrc), IsOk());
    ASSERT_THAT(MountExt4(*cache_, kCacheDir), IsOk());
    ASSERT_THAT(RestartDaemon(), IsOk());
  }

  // The tree the restarted daemon serves is the backing filesystem's.
  void RecoverAndCompare() {
    ASSERT_NO_FATAL_FAILURE(Recover());
    EXPECT_THAT(CompareTrees(kSrc, kMnt), IsOk());
  }

  // A directory with two children moved from d1 to d2, cut at `where`. The
  // disks outlive a test (one guest runs them all), so each case works in a
  // directory of its own, `tag`.
  void MoveDirectoryWithChildren(HoldPoint where, std::string_view tag) {
    std::string base = absl::StrCat(kSrc, "/", tag);
    std::string served = absl::StrCat(kMnt, "/", tag);

    ASSERT_THAT(Mkdir(base), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(base, "/d1")), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(base, "/d2")), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(base, "/d1/dir")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(base, "/d1/dir/a"), "a"), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(base, "/d1/dir/b"), "b"), IsOk());
    syscalls::sync();

    ASSERT_THAT(StartDaemon(tag), IsOk());
    // Looks the names up, so the rename itself starts from a warm cache.
    ASSERT_THAT(
        BackingFstatat(DirFd::kCwd, absl::StrCat(served, "/d1/dir/a"), 0),
        IsOk());
    // What the cache learned is on its disk, so that a phase 1 that is not
    // durable leaves the restart a cache that still has the old names.
    ASSERT_THAT(SyncFilesystem(kCacheDir), IsOk());

    CutDuring(
        where, [&base] { return Exists(absl::StrCat(base, "/d2/dir")); },
        [&served] {
          // Never answered, so the mount's death fails the rename.
          EXPECT_THAT(
              BackingRenameat2(DirFd::kCwd, absl::StrCat(served, "/d1/dir"),
                               DirFd::kCwd, absl::StrCat(served, "/d2/dir"), 0),
              Not(IsOk()));
        });
    if (HasFatalFailure()) return;
    RecoverAndCompare();
  }

  // The file d1/a exchanged with d2/b, cut at `where`, in a directory `tag` as
  // above.
  void ExchangeWith(Partner partner, HoldPoint where, std::string_view tag) {
    std::string base = absl::StrCat(kSrc, "/", tag);
    std::string served = absl::StrCat(kMnt, "/", tag);
    std::string a = absl::StrCat(base, "/d1/a");
    std::string b = absl::StrCat(base, "/d2/b");
    std::vector<std::string_view> names = {"/d1", "/d2", "/d1/a", "/d2/b"};

    ASSERT_THAT(Mkdir(base), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(base, "/d1")), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(base, "/d2")), IsOk());
    ASSERT_THAT(WriteFile(a, "a"), IsOk());
    if (partner == Partner::kDirectory) {
      ASSERT_THAT(Mkdir(b), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(b, "/child"), "child"), IsOk());
    } else {
      ASSERT_THAT(WriteFile(b, "bbbb"), IsOk());
    }
    syscalls::sync();
    absl::StatusOr<ino_t> inode_a = InodeOf(a);
    ASSERT_THAT(inode_a, IsOk());

    ASSERT_THAT(StartDaemon(tag), IsOk());
    // Reads each name and its attributes into the cache, and SyncFilesystem
    // puts them on its disk: a restart that trusts them serves the tree from
    // before the exchange. No file is read: a new access time is a reason of
    // its own for the recovery to forget the attributes.
    for (std::string_view name : names) {
      ASSERT_THAT(InodeAndTimes(absl::StrCat(served, name)), IsOk());
    }
    if (partner == Partner::kDirectory) {
      ASSERT_THAT(InodeOf(absl::StrCat(served, "/d2/b/child")), IsOk());
    }
    ASSERT_THAT(SyncFilesystem(kCacheDir), IsOk());

    CutDuring(
        where, [&] { return InodeOf(b) == inode_a; },
        [&] {
          // Never answered, so no caller was told that it happened.
          EXPECT_THAT(
              BackingRenameat2(DirFd::kCwd, absl::StrCat(served, "/d1/a"),
                               DirFd::kCwd, absl::StrCat(served, "/d2/b"),
                               RENAME_EXCHANGE),
              Not(IsOk()));
        });
    if (HasFatalFailure()) return;
    ASSERT_NO_FATAL_FAILURE(Recover());

    // The disk has the side of the exchange that the case is about.
    EXPECT_EQ(InodeOf(b) == inode_a, where == HoldPoint::kAfterBackingRename);
    // Before CompareTrees, whose listings read the directories again.
    for (std::string_view name : names) {
      ASSERT_OK_AND_ASSIGN(std::string through_dcfs,
                           InodeAndTimes(absl::StrCat(served, name)));
      ASSERT_OK_AND_ASSIGN(std::string backing,
                           InodeAndTimes(absl::StrCat(base, name)));
      EXPECT_EQ(through_dcfs, backing) << tag << name;
    }
    EXPECT_THAT(CompareTrees(kSrc, kMnt), IsOk());
  }

  std::string tag_;
  absl_nullable std::unique_ptr<FaultDisk> backing_;
  absl_nullable std::unique_ptr<FaultDisk> cache_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  FileDescriptor event_;
  FileDescriptor gate_;
};

struct MoveCut {
  std::string_view name;
  HoldPoint where;
  std::string_view tag;
};

class DirectoryMoveCrashTest : public RenameCrashTest,
                               public testing::WithParamInterface<MoveCut> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DirectoryMoveCrashTest, TheBackingsTreeIsServed) {
  MoveDirectoryWithChildren(GetParam().where, GetParam().tag);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, DirectoryMoveCrashTest,
    testing::Values(
        // Not evidence against a lost phase 1: the cache and the backing agree
        // on the old names even if phase 1 were lost. It checks that a cut
        // before the backing rename leaves the old tree served, and the
        // harness's before-point.
        MoveCut{"DirectoryMovedCutBeforeTheBackingRename",
                HoldPoint::kBeforeBackingRename, "before"},
        MoveCut{"DirectoryMovedCutAfterTheBackingRename",
                HoldPoint::kAfterBackingRename, "after"}),
    bedrock::CaseName());

struct ExchangeCut {
  std::string_view name;
  Partner partner;
  HoldPoint where;
  std::string_view tag;
};

class ExchangeCrashTest : public RenameCrashTest,
                          public testing::WithParamInterface<ExchangeCut> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ExchangeCrashTest, TheBackingsTreeIsServed) {
  ExchangeWith(GetParam().partner, GetParam().where, GetParam().tag);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, ExchangeCrashTest,
    testing::Values(
        ExchangeCut{"FilesExchangedCutBeforeTheBackingRename", Partner::kFile,
                    HoldPoint::kBeforeBackingRename, "ff_before"},
        ExchangeCut{"FilesExchangedCutAfterTheBackingRename", Partner::kFile,
                    HoldPoint::kAfterBackingRename, "ff_after"},
        ExchangeCut{"FileAndDirectoryExchangedCutBeforeTheBackingRename",
                    Partner::kDirectory, HoldPoint::kBeforeBackingRename,
                    "fd_before"},
        ExchangeCut{"FileAndDirectoryExchangedCutAfterTheBackingRename",
                    Partner::kDirectory, HoldPoint::kAfterBackingRename,
                    "fd_after"}),
    bedrock::CaseName());

// A daemon that is gone before it reaches the hold would leave the test
// waiting on the FIFO until the timeout, with nothing of its log.
TEST_F(RenameCrashTest, ADaemonGoneBeforeItsHoldFailsTheTestWithItsLog) {
  ASSERT_THAT(StartDaemon("gone"), IsOk());
  // Not mount_->Kill() in the thread: CutDuring writes mount_ meanwhile.
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount_->Running());
  ::testing::TestPartResultArray failures;
  {
    ::testing::ScopedFakeTestPartResultReporter reporter(
        ::testing::ScopedFakeTestPartResultReporter::
            INTERCEPT_ONLY_CURRENT_THREAD,
        &failures);
    CutDuring(
        HoldPoint::kBeforeBackingRename, [] { return false; },
        [pid] { EXPECT_THAT(syscalls::kill(pid, SIGKILL), IsOk()); });
  }
  ASSERT_EQ(failures.size(), 1);
  EXPECT_THAT(
      failures.GetTestPartResult(0),
      ::testing::AllOf(
          ::testing::Property(&::testing::TestPartResult::fatally_failed, true),
          ::testing::Property(
              &::testing::TestPartResult::message,
              ::testing::HasSubstr("did not reach the hold point"))));
}

}  // namespace
}  // namespace dcfs
