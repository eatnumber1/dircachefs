// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a program's sync calls make durable of a file it wrote on a dcfs
// mount, and natively on ext4: stores through a writable MAP_SHARED mapping
// of one file and a write(2) of another, over blocks that were durable
// before. Two facts for each call: whether the backing file holds the stores
// when the call returns, and whether a power cut right then keeps them.
//
// - Natively every call keeps what it covers (the control; with no call the
//   cut loses both files' changes).
// - With passthrough the mapping is the backing file's (fs/fuse/
//   passthrough.c:fuse_passthrough_mmap), so sync(2), msync(2) and
//   DCFS_IOC_SYNC keep the stores as natively. syncfs(2) of the mount keeps
//   nothing: the FUSE superblock has no dirty page, and
//   fs/fuse/inode.c:fuse_sync_fs returns at !fc->sync_fs (dcfs(8),
//   "Limitations").
// - Without passthrough the stores are dirty pages of the FUSE inode, which
//   reach the daemon as background WRITEs. fsync(2) and msync(2) of the file
//   wait for them (fs/fuse/file.c:fuse_fsync). syncfs(2) and sync(2) start
//   them and do not wait: on 6.12 a page's writeback ends as its WRITE is
//   queued (fuse_writepage_locked's temporary folio), on 6.18.68 and 7.3.9
//   fs/fs-writeback.c:sync_inodes_sb returns at SB_I_NO_DATA_INTEGRITY
//   (76f9377cd2ab, v7.0, and its backport). So sync(2) can sync the backing
//   before the stores are in it. DCFS_IOC_SYNC starts no writeback of the
//   FUSE inode's pages at all.
// - The unmap calls close the files before the stores, so that the unmap
//   alone can wait: the close's FLUSH waits for every queued WRITE
//   (fs/fuse/file.c:fuse_flush). Call::kUnmap (no call after it) shows, on
//   6.18.68 and 7.3.9, that the unmap brings the stores into the backing
//   file (fuse_vma_close, write_inode_now) and that the cut still loses
//   them and the write(2): it is no sync point. DCFS_IOC_SYNC and a
//   read-only remount after it keep the stores. An unmount of dcfs after it
//   keeps nothing, with passthrough or without: dcfs's stop makes no
//   request to the backing disk (russ, 2026-12-22; docs/manual.md, "Making a
//   dcfs mount durable"; formal/limitations/app_sync_unmount). With
//   passthrough the unmap changes nothing. On 6.12 the unmap's WRITEs are
//   queued, not served (fuse_writepage_locked), and nothing orders them before
//   the call that follows, so the declined unmap cases are skipped there and
//   show nothing about 6.12.
//
// The daemon is stopped (SIGSTOP) over the calls that need nothing from it,
// so a WRITE they start is not served before they return, and a call that
// returned did not wait for it: no verdict depends on speed. A kernel whose
// syncfs or sync waited for the WRITEs would hang here until the guest's
// limit: these facts, dcfs(8) and formal/app_sync.tla then change.
//
// The cut is dm-flakey's drop_writes on the backing's disk
// (guest/fault_disk.h); dcfs is unmounted after it.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AnyOf;
using ::testing::HasSubstr;
using ::testing::Not;

// A SCSI disk, as in remount_ro_durable_test (sdb is TEST_TMPDIR, which
// holds the cache database).
constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kMnt = "/mnt";
// The page size of x86-64, one block of the files.
constexpr size_t kBlock = 4096;
// The mapping's stores: every other page, so that no two share a WRITE, and
// more WRITEs than FUSE sends the daemon at once (FUSE_DEFAULT_MAX_BACKGROUND
// 12, fs/fuse, Linux v7.3-rc7; the rest wait in the background queue).
constexpr size_t kStores = 64;
constexpr size_t kStride = 2 * kBlock;
constexpr size_t kLength = kStores * kStride;
constexpr char kOld = 'o';
constexpr char kNew = 'n';

enum class Through {
  kNative,       // the backing filesystem itself
  kPassthrough,  // dcfs, the kernel's own reads and writes of the backing
  kDeclined,     // dcfs over an overlayfs over an overlayfs: the daemon's
};
enum class Call {
  kNone,
  kSyncfs,
  kSync,
  kFsync,
  kMsync,
  kIoctlSync,
  // After the mapping is gone and the files are closed (the files are closed
  // before the stores, so that the unmap alone waits for the WRITEs, not the
  // close's FLUSH). kUnmap is the control: no call after it. The two after
  // the ioctl are refused with EBUSY without the unmap.
  kUnmap,
  kUnmapAndIoctlSync,
  kUnmapAndRemountReadOnly,
  kUnmapAndUnmount,
};
enum class Daemon {
  kServes,
  kStopped,  // from before the stores until after the cut
};

// What is left of the mapping's stores, all or none, and of the write(2) of
// the other file.
struct Outcome {
  // The backing file holds the stores when the call returns.
  bool stores_reached = true;
  // The cut keeps the stores.
  bool stores_kept = true;
  // The cut keeps the write(2); nullopt: the call does not cover that file.
  std::optional<bool> write_kept = true;
};

// The ext4 commits only when asked, as remount_ro_durable_test mounts it.
absl::Status MountBacking(const FaultDisk &disk) {
  return BackingMount(disk.Path().c_str(), kSrc, "ext4", 0, "commit=2147483");
}

// How many of `path`'s blocks a store goes to hold kNew.
absl::StatusOr<size_t> NewBlocks(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  size_t found = 0;
  for (size_t at = 0; at < kLength; at += kStride) {
    char byte = 0;
    ASSIGN_OR_RETURN(size_t n,
                     BackingPread(fd, &byte, 1, static_cast<off_t>(at)));
    if (n != 1) return absl::OutOfRangeError(path);
    if (byte == kNew) ++found;
  }
  return found;
}

// Lets the dcfs mount hold the stores dirty, so that nothing but the call
// under test writes them back: a store to a page under writeback waits for
// it, for ever with the daemon stopped. FUSE limits a mount's dirty pages to
// 1% of the machine's, strictly (fs/fuse/inode.c:fuse_bdi_init, Linux
// v7.3-rc7), and on 6.12 a mount that has written nothing yet has a share
// near zero, so its first dirty page starts the writeback
// (mm/page-writeback.c:__wb_calc_thresh, v6.12, which lacks the floor v6.18
// has). The files: Documentation/ABI/testing/sysfs-class-bdi.
absl::Status LetPagesStayDirty() {
  ASSIGN_OR_RETURN(struct stat mount, syscalls::stat(kMnt));
  std::string bdi = absl::StrCat("/sys/class/bdi/", major(mount.st_dev), ":",
                                 minor(mount.st_dev));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(bdi, "/strict_limit"), "0"));
  // In percent of the machine's limit; the minimum may not pass the maximum.
  RETURN_IF_ERROR(WriteFile(absl::StrCat(bdi, "/max_ratio"), "100"));
  return WriteFile(absl::StrCat(bdi, "/min_ratio"), "50");
}

// `mount -o remount,ro` of the dcfs mount, as mount(8) runs its helper.
absl::Status RemountReadOnly(const std::string &source) {
  std::vector<std::string> argv = {"mount.dcfs", "-o", "remount,ro", source,
                                   std::string(kMnt)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kDcfsBinary, argv, Capture::kOutput));
  if (WIFEXITED(run.wait_status) && WEXITSTATUS(run.wait_status) == 0) {
    return absl::OkStatus();
  }
  return absl::InternalError(
      absl::StrCat(DescribeWaitStatus(run.wait_status), ": ", run.output));
}

// Whether the unmap's writeback ends with its WRITEs queued, not served, so
// that what follows it may come before them or not: on 6.12
// (fuse_writepage_locked, fs/fuse/file.c, v6.12; dcfs(8), "Limitations").
// No event orders them, so the cases that unmap with the daemon serving have
// no verdict there.
absl::StatusOr<bool> UnmapLeavesWritesQueued() {
  ASSIGN_OR_RETURN(struct utsname uts, syscalls::uname());
  return absl::StartsWith(std::string_view(uts.release), "6.12.");
}

// Whether `call` takes the mapping down first.
bool Unmaps(Call call) {
  switch (call) {
    case Call::kUnmap:
    case Call::kUnmapAndIoctlSync:
    case Call::kUnmapAndRemountReadOnly:
    case Call::kUnmapAndUnmount:
      return true;
    default:
      return false;
  }
}

class SyncCallsFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // No periodic sync point and no kernel writeback: nothing but the call
    // under test writes anything back.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_ = std::make_unique<QuietWriteback>(std::move(quiet));
    ASSERT_OK_AND_ASSIGN(disk_, FaultDisk::Wrap("fsynccalls", kDisk));
    // The guest or an earlier case may already have kSrc.
    ASSERT_THAT(Mkdir(kSrc),
                AnyOf(IsOk(), StatusIs(absl::StatusCode::kAlreadyExists)));
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
  }

  // Takes down whatever the case got to, in the order it needs, with no
  // ASSERT: a case that failed halfway must not fail the cases after it (one
  // guest runs them all, on one disk).
  void TearDown() override {
    // A stopped daemon cannot serve what taking the mapping down waits for.
    if (daemon_stopped_) EXPECT_THAT(mount_->Continue(), IsOk());
    daemon_stopped_ = false;
    if (!map_.empty()) {
      EXPECT_THAT(syscalls::munmap(map_.data(), map_.size()), IsOk());
      map_ = {};
    }
    mapped_ = FileDescriptor();
    written_ = FileDescriptor();
    root_ = FileDescriptor();
    if (mount_ != nullptr) {
      EXPECT_THAT(mount_->Unmount(), IsOk());
      mount_.reset();
    }
    EXPECT_THAT(UnmountOverlays(), IsOk());
    if (disk_ != nullptr) EXPECT_THAT(disk_->Heal(), IsOk());
    if (backing_mounted_) EXPECT_THAT(BackingUmount2(kSrc, 0), IsOk());
    backing_mounted_ = false;
    disk_.reset();
  }

  // The stores and the write(2) `through` what is named, `call`, the cut, and
  // what is left.
  void Check(Through through, Call call, Daemon daemon,
             const Outcome &expected) {
    ASSERT_NO_FATAL_FAILURE(Serve(through));
    char byte = kNew;
    ASSERT_THAT(BackingPwrite(written_, &byte, 1, 0), IsOkAndHolds(1));
    // The mapping stays without its descriptor. A descriptor left open would
    // be closed by the child that switches the disk, as it execs, and that
    // close's FLUSH waits for the daemon; and the close's FLUSH waits for
    // every WRITE the stores will queue, so that an unmap that follows it
    // would show the FLUSH's wait, not its own.
    if (daemon == Daemon::kStopped || Unmaps(call)) {
      ASSERT_THAT(CloseFiles(), IsOk());
    }
    if (daemon == Daemon::kStopped) {
      ASSERT_THAT(mount_->Stop(), IsOk());
      daemon_stopped_ = true;
    }
    for (size_t at = 0; at < kLength; at += kStride) map_[at] = kNew;

    ASSERT_THAT(Make(call), IsOk());

    absl::StatusOr<size_t> reached =
        NewBlocks(absl::StrCat(source_, "/mapped"));
    ASSERT_THAT(disk_->DropWrites(), IsOk());
    if (daemon == Daemon::kStopped) {
      ASSERT_THAT(mount_->Continue(), IsOk());
      daemon_stopped_ = false;
    }
    ASSERT_NO_FATAL_FAILURE(MountBackingAgain());
    EXPECT_THAT(reached, IsOkAndHolds(expected.stores_reached ? kStores : 0))
        << "the stores in the backing file as the call returned";
    EXPECT_THAT(NewBlocks(absl::StrCat(on_disk_, "/mapped")),
                IsOkAndHolds(expected.stores_kept ? kStores : 0))
        << "the stores after the cut";
    if (expected.write_kept.has_value()) {
      EXPECT_THAT(NewBlocks(absl::StrCat(on_disk_, "/written")),
                  IsOkAndHolds(*expected.write_kept ? 1 : 0))
          << "the write(2) after the cut";
    }
  }

 private:
  // Makes the two files, durable, and opens them through what is named.
  void Serve(Through through) {
    // The disk outlives a case (one guest runs them all): each has a
    // directory of its own.
    std::string name = absl::StrReplaceAll(
        ::testing::UnitTest::GetInstance()->current_test_info()->name(),
        {{"/", "_"}});
    source_ = absl::StrCat(kSrc, "/", name);
    ASSERT_THAT(Mkdir(source_), IsOk());
    on_disk_ = source_;
    if (through == Through::kDeclined) {
      std::string dir = source_;
      std::string base = absl::StrCat(dir, "/base");
      ASSERT_THAT(Mkdir(base), IsOk());
      ASSERT_OK_AND_ASSIGN(std::string lower, Overlay(dir, "one", base));
      overlays_.push_back(lower);
      ASSERT_OK_AND_ASSIGN(source_, Overlay(dir, "two", lower));
      overlays_.push_back(source_);
      on_disk_ = absl::StrCat(dir, "/two_upper");
    }
    std::string old(kLength, kOld);
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/mapped"), old), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/written"), old), IsOk());
    // Makes the files durable on the ext4 alone: sync(2) can leave a flusher
    // request pending that writes the stores back later.
    ASSERT_OK_AND_ASSIGN(FileDescriptor backing,
                         syscalls::open(kSrc, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingSyncfs(backing), IsOk());
    ASSERT_THAT(NewBlocks(absl::StrCat(on_disk_, "/mapped")), IsOkAndHolds(0));

    std::string served = source_;
    if (through != Through::kNative) {
      ASSERT_OK_AND_ASSIGN(
          mount_,
          StartDcfsMount({.source = source_,
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                          .flags = {"stderrthreshold=0"}}));
      served = kMnt;
      ASSERT_THAT(LetPagesStayDirty(), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(
        mapped_, syscalls::open(absl::StrCat(served, "/mapped"), O_RDWR));
    ASSERT_OK_AND_ASSIGN(
        written_, syscalls::open(absl::StrCat(served, "/written"), O_RDWR));
    ASSERT_OK_AND_ASSIGN(root_, syscalls::open(served, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(
        void *map, syscalls::mmap(nullptr, kLength, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, mapped_, 0));
    map_ = SpanOf(static_cast<char *>(map), kLength);
    // The children that switch the disk have no copy of it: taking a copy
    // down waits for the pages' writeback (fs/fuse/file.c:fuse_vma_close),
    // and so for a stopped daemon.
    ASSERT_THAT(MadviseDontFork(map_.data(), map_.size()), IsOk());
    // The pages read in, so that the stores need nothing from the daemon.
    for (size_t at = 0; at < kLength; at += kStride) ASSERT_EQ(map_[at], kOld);
    if (mount_ == nullptr) return;
    ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
    if (through == Through::kDeclined) {
      ASSERT_THAT(log, HasSubstr(kPassthroughOff));
    } else {
      ASSERT_THAT(log, Not(HasSubstr(kPassthroughOff)));
    }
  }

  // Closes the two files; again, nothing.
  absl::Status CloseFiles() {
    if (closed_) return absl::OkStatus();
    closed_ = true;
    RETURN_IF_ERROR(mapped_.Close());
    return written_.Close();
  }

  // Takes the mapping down, and closes everything on the mount.
  absl::Status LetGo() {
    if (!map_.empty()) {
      RETURN_IF_ERROR(syscalls::munmap(map_.data(), map_.size()));
      map_ = {};
      RETURN_IF_ERROR(root_.Close());
    }
    return CloseFiles();
  }

  absl::Status UnmountDcfs() {
    if (mount_ == nullptr) return absl::OkStatus();
    RETURN_IF_ERROR(mount_->Unmount());
    mount_.reset();
    return absl::OkStatus();
  }

  absl::Status Make(Call call) {
    switch (call) {
      case Call::kNone:
        return absl::OkStatus();
      case Call::kUnmap:
        return LetGo();
      case Call::kSyncfs:
        return BackingSyncfs(root_);
      case Call::kSync:
        syscalls::sync();
        return absl::OkStatus();
      case Call::kFsync:
        return BackingFsync(mapped_);
      case Call::kMsync:
        return syscalls::msync(map_.data(), map_.size(), MS_SYNC);
      case Call::kIoctlSync:
        return BackingIoctl<kDcfsIocSync>(root_).status();
      case Call::kUnmapAndIoctlSync: {
        RETURN_IF_ERROR(LetGo());
        ASSIGN_OR_RETURN(FileDescriptor root,
                         syscalls::open(kMnt, O_RDONLY | O_DIRECTORY));
        return BackingIoctl<kDcfsIocSync>(root).status();
      }
      case Call::kUnmapAndRemountReadOnly:
        RETURN_IF_ERROR(LetGo());
        return RemountReadOnly(source_);
      case Call::kUnmapAndUnmount:
        RETURN_IF_ERROR(LetGo());
        return UnmountDcfs();
    }
    return absl::InvalidArgumentError("no such call");
  }

  // After the cut: closes everything that holds the backing filesystem, and
  // mounts it as its disk holds it.
  void MountBackingAgain() {
    ASSERT_THAT(LetGo(), IsOk());
    ASSERT_THAT(UnmountDcfs(), IsOk());
    ASSERT_THAT(UnmountOverlays(), IsOk());
    // Plain: nothing holds it, so the mount below reads the disk, not this
    // one's memory.
    backing_mounted_ = false;
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    ASSERT_THAT(disk_->Heal(), IsOk());
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
  }

  // Unmounts the overlays, the last first; each is forgotten as it goes.
  absl::Status UnmountOverlays() {
    while (!overlays_.empty()) {
      std::string last = overlays_.back();
      overlays_.pop_back();
      RETURN_IF_ERROR(BackingUmount2(last, 0));
    }
    return absl::OkStatus();
  }

  absl_nullable std::unique_ptr<QuietWriteback> quiet_;
  absl_nullable std::unique_ptr<FaultDisk> disk_;
  // What is served, and the directory of the ext4 that holds the files.
  std::string source_;
  std::string on_disk_;
  // The overlayfs mounts, in the order they were made.
  std::vector<std::string> overlays_;
  bool backing_mounted_ = false;
  bool daemon_stopped_ = false;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  FileDescriptor mapped_;
  FileDescriptor written_;
  bool closed_ = false;  // both
  // The root of what is served.
  FileDescriptor root_;
  std::span<char> map_;
};

struct SyncCall {
  std::string_view name;
  Through through;
  Call call;
  Daemon daemon;
  Outcome kept;
};

class SyncCallTest : public SyncCallsFactsTest,
                     public testing::WithParamInterface<SyncCall> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SyncCallTest, KeepsWhatItShould) {
  Check(GetParam().through, GetParam().call, GetParam().daemon,
        GetParam().kept);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SyncCallTest,
    testing::Values(SyncCall{"NativelyNoCallKeepsNothing",
                             Through::kNative,
                             Call::kNone,
                             Daemon::kServes,
                             {.stores_kept = false, .write_kept = false}},
                    SyncCall{"NativelySyncfsKeepsBoth",
                             Through::kNative,
                             Call::kSyncfs,
                             Daemon::kServes,
                             {}},
                    SyncCall{"NativelySyncKeepsBoth",
                             Through::kNative,
                             Call::kSync,
                             Daemon::kServes,
                             {}},
                    SyncCall{"NativelyFsyncKeepsTheStores",
                             Through::kNative,
                             Call::kFsync,
                             Daemon::kServes,
                             {.write_kept = std::nullopt}},
                    SyncCall{"NativelyMsyncKeepsTheStores",
                             Through::kNative,
                             Call::kMsync,
                             Daemon::kServes,
                             {.write_kept = std::nullopt}},
                    SyncCall{"WithPassthroughSyncfsKeepsNothing",
                             Through::kPassthrough,
                             Call::kSyncfs,
                             Daemon::kStopped,
                             {.stores_kept = false, .write_kept = false}},
                    SyncCall{"WithPassthroughSyncKeepsBoth",
                             Through::kPassthrough,
                             Call::kSync,
                             Daemon::kStopped,
                             {}},
                    SyncCall{"WithPassthroughFsyncKeepsTheStores",
                             Through::kPassthrough,
                             Call::kFsync,
                             Daemon::kServes,
                             {.write_kept = std::nullopt}},
                    SyncCall{"WithPassthroughMsyncKeepsTheStores",
                             Through::kPassthrough,
                             Call::kMsync,
                             Daemon::kStopped,
                             {.write_kept = std::nullopt}},
                    SyncCall{"WithPassthroughTheIoctlKeepsBoth",
                             Through::kPassthrough,
                             Call::kIoctlSync,
                             Daemon::kServes,
                             {}},
                    SyncCall{"WithPassthroughAReadOnlyRemountKeepsBoth",
                             Through::kPassthrough,
                             Call::kUnmapAndRemountReadOnly,
                             Daemon::kServes,
                             {}},
                    SyncCall{"WithPassthroughAnUnmountKeepsNothing",
                             Through::kPassthrough,
                             Call::kUnmapAndUnmount,
                             Daemon::kServes,
                             {.stores_kept = false, .write_kept = false}},
                    SyncCall{"DeclinedSyncfsReturnsBeforeTheStoresArrive",
                             Through::kDeclined,
                             Call::kSyncfs,
                             Daemon::kStopped,
                             {.stores_reached = false,
                              .stores_kept = false,
                              .write_kept = false}},
                    SyncCall{"DeclinedSyncReturnsBeforeTheStoresArrive",
                             Through::kDeclined,
                             Call::kSync,
                             Daemon::kStopped,
                             {.stores_reached = false, .stores_kept = false}},
                    SyncCall{"DeclinedFsyncKeepsTheStores",
                             Through::kDeclined,
                             Call::kFsync,
                             Daemon::kServes,
                             {.write_kept = std::nullopt}},
                    SyncCall{"DeclinedMsyncKeepsTheStores",
                             Through::kDeclined,
                             Call::kMsync,
                             Daemon::kServes,
                             {.write_kept = std::nullopt}},
                    SyncCall{"DeclinedTheIoctlMissesTheStoresStillMapped",
                             Through::kDeclined,
                             Call::kIoctlSync,
                             Daemon::kServes,
                             {.stores_reached = false, .stores_kept = false}},
                    SyncCall{"WithPassthroughAnUnmapAloneKeepsNothing",
                             Through::kPassthrough,
                             Call::kUnmap,
                             Daemon::kServes,
                             {.stores_kept = false, .write_kept = false}}),
    bedrock::CaseName());

// With the files closed before the stores, the unmap alone is what waits for
// the WRITEs, where it does: on 6.12 it does not, and the daemon serving them
// while the call after the unmap runs, no event orders the two, so there is
// no verdict to give there.
constexpr std::string_view kUnmapDoesNotWait =
    "6.12: the unmap leaves the WRITEs queued (fuse_writepage_locked), and "
    "nothing orders them before what follows it";

class SyncCallAfterAnUnmapTest : public SyncCallsFactsTest,
                                 public testing::WithParamInterface<SyncCall> {
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SyncCallAfterAnUnmapTest, KeepsWhatItShould) {
  ASSERT_OK_AND_ASSIGN(bool queued, UnmapLeavesWritesQueued());
  if (queued) GTEST_SKIP() << kUnmapDoesNotWait;
  Check(GetParam().through, GetParam().call, GetParam().daemon,
        GetParam().kept);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SyncCallAfterAnUnmapTest,
    testing::Values(SyncCall{"DeclinedAnUnmapAloneReachesButKeepsNothing",
                             Through::kDeclined,
                             Call::kUnmap,
                             Daemon::kServes,
                             {.stores_kept = false, .write_kept = false}},
                    SyncCall{"DeclinedTheIoctlKeepsBothOnceUnmapped",
                             Through::kDeclined,
                             Call::kUnmapAndIoctlSync,
                             Daemon::kServes,
                             {}},
                    SyncCall{"DeclinedAReadOnlyRemountKeepsBoth",
                             Through::kDeclined,
                             Call::kUnmapAndRemountReadOnly,
                             Daemon::kServes,
                             {}},
                    SyncCall{"DeclinedAnUnmountReachesButKeepsNothing",
                             Through::kDeclined,
                             Call::kUnmapAndUnmount,
                             Daemon::kServes,
                             {.stores_kept = false, .write_kept = false}}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
