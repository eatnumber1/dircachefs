// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a program's calls for durability get through dcfs (row F1643;
// formal/app_sync.tla): `mount -o remount,ro` of the dcfs mount through its
// helper (RemountKept) and DCFS_IOC_SYNC (IoctlKept) make what was written
// through dcfs durable on the backing filesystem, as the same remount of
// the backing filesystem itself does natively
// (guest/kernel_facts_remount_test.cc). The power cut is dm-flakey's
// drop_writes on the backing's disk (guest/fault_disk.h) right after the
// call, with no other sync: the daemon is killed, not stopped. A sync that
// fails fails the remount (and the ioctl, with its error); a remount that
// changes no read-only state syncs nothing; a dead mount's remount fails
// and changes nothing.
//
// The failed syncs are real ones: the backing filesystem remounted
// read-only under dcfs, whose sync point then refuses (dcfs/backing.cc,
// SyncfsMadeDurable: EROFS), which leaves the mount read-only; and the cache
// disk failing its writes (dm-flakey error_writes), whose durable point then
// fails with EIO, which puts the mount back as it was.
//
// One target per filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names it.

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
// SCSI disks, as in fault_lookup_test: sdc the backing filesystem's, sdd the
// cache database's, each behind a FaultDisk (sdb is TEST_TMPDIR).
constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kCacheDisk = "/dev/dcfs-scsi/sdd";
constexpr std::string_view kCacheDir = "/cache";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kData = "written through dcfs with no fsync\n";

// The backing filesystem commits only when asked (commit=2147483 for ext4 and
// btrfs, as fault_lookup_test mounts it; xfs has no such option, and an ext4
// without a journal refuses it).
#ifdef DCFS_NO_JOURNAL
constexpr bool kTakesCommit = false;
#else
constexpr bool kTakesCommit = kFstype != "xfs";
#endif
constexpr std::string_view kMountOptions = kTakesCommit ? "commit=2147483" : "";

absl::Status MountBacking(const FaultDisk &disk) {
  std::string options(kMountOptions);
  return BackingMount(disk.Path().c_str(), kSrc, std::string(kFstype).c_str(),
                      0, options.empty() ? nullptr : options.c_str());
}

// The backing filesystem itself remounted read-only or read-write again.
absl::Status RemountBacking(const FaultDisk &disk, bool read_only) {
  std::string options(kMountOptions);
  return BackingMount(disk.Path().c_str(), kSrc, std::string(kFstype).c_str(),
                      read_only ? MS_REMOUNT | MS_RDONLY : MS_REMOUNT,
                      options.empty() ? nullptr : options.c_str());
}

// `mount -o OPTIONS` of the dcfs mount, as mount(8) runs the helper for it
// (the binary under the name its argv[0] dispatch reads). An error, with
// the helper's output, unless it exits 0.
absl::Status RunHelper(std::string_view options) {
  std::vector<std::string> argv = {"mount.dcfs", "-o", std::string(options),
                                   std::string(kSrc), std::string(kMnt)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kDcfsBinary, argv, Capture::kOutput));
  if (WIFEXITED(run.wait_status) && WEXITSTATUS(run.wait_status) == 0) {
    return absl::OkStatus();
  }
  return absl::InternalError(absl::StrCat("mount.dcfs -o ", options, " ",
                                          DescribeWaitStatus(run.wait_status),
                                          ": ", run.output));
}

// Whether the mount at `path` is read-only.
absl::StatusOr<bool> ReadOnly(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(fd));
  return (vfs.f_flag & ST_RDONLY) != 0;
}

// DCFS_IOC_SYNC on `path`, opened for reading, as `as`.
absl::Status IoctlSync(std::string_view path, const Identity &as) {
  return InChild(
             [path]() -> absl::StatusOr<std::string> {
               ASSIGN_OR_RETURN(FileDescriptor fd,
                                BackingOpenat(DirFd::kCwd, path, O_RDONLY));
               RETURN_IF_ERROR(BackingIoctl<kDcfsIocSync>(fd).status());
               return "";
             },
             as)
      .status();
}

// The options of the topmost mount at `path`, from its line in
// /proc/self/mountinfo (proc_pid_mountinfo(5)): what a stat of a dead mount
// cannot say. `per_mount`: the sixth field; `superblock`: the last.
struct Options {
  std::string per_mount;
  std::string superblock;
};
absl::StatusOr<Options> MountOptions(std::string_view path) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, "/proc/self/mountinfo", O_RDONLY));
  ASSIGN_OR_RETURN(std::string mountinfo, ReadAllFromBacking(fd));
  // Mount point and options: the fifth and sixth fields.
  constexpr size_t kMountPoint = 4;
  constexpr size_t kOptions = 5;
  std::optional<Options> found;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > kOptions && fields[kMountPoint] == path) {
      found = Options{.per_mount = std::string(fields[kOptions]),
                      .superblock = std::string(fields.back())};
    }
  }
  if (!found.has_value()) return absl::NotFoundError(path);
  return *found;
}

absl::StatusOr<std::string> Contents(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return ReadAllFromBacking(fd);
}

class RemountReadOnlyDurableTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_, FaultDisk::Wrap("fdurable", kDisk));
    // The guest or an earlier case may already have kSrc.
    ASSERT_THAT(OkIfErrno(Mkdir(kSrc), EEXIST), IsOk());
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
    ASSERT_OK_AND_ASSIGN(cache_disk_, FaultDisk::Wrap("fdcache", kCacheDisk));
    // The guest or an earlier case may already have kCacheDir.
    ASSERT_THAT(OkIfErrno(Mkdir(kCacheDir), EEXIST), IsOk());
    // The cache filesystem commits only when asked (commit=2147483, as the
    // backing's): no journal commit of the jbd2 timer meets the failing
    // writes, so a failure surfaces at the durable point's fsync, which
    // ends the run, and nowhere before it.
    ASSERT_THAT(BackingMount(cache_disk_->Path().c_str(), kCacheDir, "ext4", 0,
                             "commit=2147483"),
                IsOk());
    cache_mounted_ = true;
    // No periodic sync point and no kernel writeback: nothing but the call
    // under test makes the writes durable.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_ = std::make_unique<QuietWriteback>(std::move(quiet));
    ASSERT_OK_AND_ASSIGN(mount_,
                         StartDcfsMount({.source = std::string(kSrc),
                                         .mountpoint = std::string(kMnt),
                                         .cache_db = CacheDb()}));
  }

  void TearDown() override {
    // Plain unmounts: the disk is removed after them.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    if (backing_mounted_) EXPECT_THAT(BackingUmount2(kSrc, 0), IsOk());
    disk_.reset();
    // Each case has a cache of its own (CacheDb), left in place, and the
    // cache filesystem mounted afresh: the cache disk failing its writes can
    // abort its journal and leave it read-only, which the next mount clears.
    if (cache_disk_ != nullptr) EXPECT_THAT(cache_disk_->Heal(), IsOk());
    if (cache_mounted_) EXPECT_THAT(BackingUmount2(kCacheDir, 0), IsOk());
    cache_disk_.reset();
  }

  // A directory and a file's data, through dcfs, with no fsync. The disk
  // outlives a case (one guest runs them all), so each writes under a name
  // of its own.
  static void Write() {
    ASSERT_THAT(Mkdir(Served("")), IsOk());
    ASSERT_THAT(WriteFile(Served("/f"), kData), IsOk());
  }

  // The case's own cache database: the disk outlives a case.
  static std::string CacheDb() { return absl::StrCat(kCacheDir, Dir(), ".db"); }

  static std::string Dir() {
    return absl::StrCat(
        "/", ::testing::UnitTest::GetInstance()->current_test_info()->name());
  }
  // `leaf` of the case's directory, through dcfs and on the backing.
  static std::string Served(std::string_view leaf) {
    return absl::StrCat(kMnt, Dir(), leaf);
  }
  static std::string Backing(std::string_view leaf) {
    return absl::StrCat(kSrc, Dir(), leaf);
  }

  // The power cut on the backing's disk, the daemon killed with no sync,
  // and the backing filesystem as its disk holds it.
  void CutAndMountBackingAgain() {
    ASSERT_THAT(disk_->DropWrites(), IsOk());
    ASSERT_THAT(mount_->Crash(), IsOk());
    mount_.reset();
    // Plain: the daemon, reaped, holds nothing of it, so the mount below
    // reads the disk, not this one's memory.
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    backing_mounted_ = false;
    ASSERT_THAT(disk_->Heal(), IsOk());
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
  }

  static void ExpectWritten() {
    absl::StatusOr<struct stat> d =
        BackingFstatat(DirFd::kCwd, Backing(""), AT_SYMLINK_NOFOLLOW);
    ASSERT_THAT(d.status(), IsOk()) << "the directory made through dcfs";
    EXPECT_TRUE(S_ISDIR(d->st_mode));
    EXPECT_THAT(Contents(Backing("/f")), IsOkAndHolds(std::string(kData)));
  }

  // A cache whose writes fail: its durable point fails with EIO, which
  // ends the run (the poison), so a sync point fails as no read-only
  // backing makes it fail. The mount is then taken down by the case
  // (EndTheFailedRun), whether the run ended or not.
  void FailTheCachesWrites() {
    ASSERT_THAT(cache_disk_->ErrorWrites(), IsOk());
  }
  void EndTheFailedRun() {
    ASSERT_THAT(mount_->Crash(), IsOk());
    mount_.reset();
    ASSERT_THAT(cache_disk_->Heal(), IsOk());
  }

  std::string DaemonLog() const {
    absl::StatusOr<std::string> log = mount_->Log();
    return log.ok() ? *log : absl::StrCat("(unreadable: ", log.status(), ")");
  }

  absl_nullable std::unique_ptr<FaultDisk> disk_;
  absl_nullable std::unique_ptr<FaultDisk> cache_disk_;
  absl_nullable std::unique_ptr<QuietWriteback> quiet_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  bool backing_mounted_ = false;
  bool cache_mounted_ = false;
};

TEST_F(RemountReadOnlyDurableTest, AReadOnlyRemountMakesTheWritesDurable) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_THAT(RunHelper("remount,ro"), IsOk());
  EXPECT_THAT(ReadOnly(kMnt), IsOkAndHolds(true));
  ASSERT_NO_FATAL_FAILURE(CutAndMountBackingAgain());
  ExpectWritten();
}

// Any caller may ask, as any may call syncfs(2) or sync(2).
TEST_F(RemountReadOnlyDurableTest, TheSyncIoctlMakesTheWritesDurable) {
  ASSERT_NO_FATAL_FAILURE(Write());
  EXPECT_THAT(IoctlSync(Served("/f"),
                        {.uid = kAliceUid, .gid = kAliceGid, .groups = {}}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(CutAndMountBackingAgain());
  ExpectWritten();
}

// A read-only backing (the administrator's remount of it, or an error):
// nothing can be made durable, so the remount fails, and the mount is left
// read-only, the safe state (russ, 2026-12-20); the ioctl answers EROFS.
TEST_F(RemountReadOnlyDurableTest,
       AReadOnlyBackingFailsTheRemountLeftReadOnly) {
  ASSERT_THAT(RemountBacking(*disk_, true), IsOk());
  EXPECT_THAT(RunHelper("remount,ro"), StatusIs(absl::StatusCode::kInternal,
                                                HasSubstr("left read-only")));
  EXPECT_THAT(ReadOnly(kMnt), IsOkAndHolds(true))
      << "a remount over a read-only backing put the mount back read-write";
  absl::Status synced = IoctlSync(kMnt, {.uid = 0, .gid = 0, .groups = {}});
  EXPECT_EQ(StatusToErrno(synced), EROFS) << synced;
  ASSERT_THAT(RemountBacking(*disk_, false), IsOk());
  ASSERT_THAT(RunHelper("remount,rw"), IsOk());
}

// A backing read-only from dcfs's start on, on purpose: natively its read-only
// remount succeeds, and so do dcfs's and the ioctl, with rows left from a run
// that wrote, and after a write that the backing refused.
TEST_F(RemountReadOnlyDurableTest, ABackingReadOnlyFromTheStartIsRemounted) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  // The mount has the flag itself, as ForcedReadOnly asks.
  std::string disk = disk_->Path();
  ASSERT_THAT(BackingMount(disk.c_str(), kSrc, std::string(kFstype).c_str(),
                           MS_RDONLY, nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount({.source = std::string(kSrc),
                                               .mountpoint = std::string(kMnt),
                                               .cache_db = CacheDb()}));
  for (bool refused : {false, true}) {
    SCOPED_TRACE(refused);
    if (refused) {
      EXPECT_EQ(StatusToErrno(Mkdir(Served("/new"))), EROFS);
    }
    EXPECT_THAT(IoctlSync(kMnt, {.uid = 0, .gid = 0, .groups = {}}), IsOk());
    ASSERT_THAT(RunHelper("remount,ro"), IsOk());
    ASSERT_THAT(RunHelper("remount,rw"), IsOk());
  }
}

// Any other failed sync (here the cache's EIO) fails the remount and puts the
// mount back as it was: read-write.
TEST_F(RemountReadOnlyDurableTest, AFailedSyncPutsTheMountBackAsItWas) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_NO_FATAL_FAILURE(FailTheCachesWrites());
  EXPECT_THAT(RunHelper("remount,ro"), StatusIs(absl::StatusCode::kInternal,
                                                HasSubstr("daemon has ended")))
      << "the daemon's log: " << DaemonLog();
  EXPECT_THAT(mount_->Log(), IsOk());
  ASSERT_OK_AND_ASSIGN(Options options, MountOptions(kMnt));
  EXPECT_THAT(options.per_mount, ::testing::StartsWith("rw"));
  EXPECT_THAT(options.superblock, ::testing::StartsWith("rw"));
  ASSERT_NO_FATAL_FAILURE(EndTheFailedRun());
}

// The same for a mount read-only by itself over a read-write superblock: the
// revert makes it read-only by itself again, not read-write.
TEST_F(RemountReadOnlyDurableTest, AFailedSyncKeepsAMountReadOnlyByItself) {
  ASSERT_NO_FATAL_FAILURE(Write());
  ASSERT_THAT(BackingMount(nullptr, kMnt, nullptr,
                           MS_REMOUNT | MS_BIND | MS_RDONLY, nullptr),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(FailTheCachesWrites());
  EXPECT_THAT(RunHelper("remount,ro"), StatusIs(absl::StatusCode::kInternal,
                                                HasSubstr("daemon has ended")))
      << "the daemon's log: " << DaemonLog();
  EXPECT_THAT(mount_->Log(), IsOk());
  ASSERT_OK_AND_ASSIGN(Options options, MountOptions(kMnt));
  EXPECT_THAT(options.per_mount, ::testing::StartsWith("ro"));
  EXPECT_THAT(options.superblock, ::testing::StartsWith("rw"));
  ASSERT_NO_FATAL_FAILURE(EndTheFailedRun());
}

// The sync is the read-only flip's: a remount of a mount already read-only,
// and one back to read-write, sync nothing, so a backing that refuses its
// sync does not fail them.
TEST_F(RemountReadOnlyDurableTest, ARemountThatMakesNothingReadOnlySyncsNot) {
  ASSERT_THAT(RunHelper("remount,ro"), IsOk());
  ASSERT_THAT(RemountBacking(*disk_, true), IsOk());
  EXPECT_THAT(RunHelper("remount,ro"), IsOk());
  EXPECT_THAT(RunHelper("remount,rw"), IsOk());
  EXPECT_THAT(ReadOnly(kMnt), IsOkAndHolds(false));
  ASSERT_THAT(RemountBacking(*disk_, false), IsOk());
}

// A dead mount (its daemon killed): nothing can make it durable, so a
// read-only remount, which would promise that, fails and leaves the mount as
// it was; unmounting it is what a dead mount needs (dcfs(8), "Shutdown,
// crashes and restarts").
TEST_F(RemountReadOnlyDurableTest, ARemountOfADeadMountFailsAndChangesNothing) {
  ASSERT_THAT(mount_->Kill(), IsOk());
  ASSERT_THAT(mount_->Reap().status(), IsOk());
  EXPECT_THAT(
      RunHelper("remount,ro"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot open its root")));
  ASSERT_OK_AND_ASSIGN(Options options, MountOptions(kMnt));
  EXPECT_THAT(options.superblock, ::testing::StartsWith("rw"))
      << "a remount of a dead mount made it read-only";
  ASSERT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());
  mount_.reset();
}

}  // namespace
}  // namespace dcfs
