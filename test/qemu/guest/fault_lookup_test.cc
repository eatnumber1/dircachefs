// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A backing read error during a cold lookup (formal/MC_probe_fail.cfg: a
// lookup's probe of the backing filesystem may fail, and the lookup then
// records nothing and replies EIO). The backing filesystem sits on a
// device-mapper device (fault_disk.h) that fails every read from a chosen
// point on. The error goes back to the caller; nothing is recorded as present
// or as absent, so when the disk is healthy again the same lookup answers what
// the backing filesystem holds (a recorded "absent" would answer ENOENT for a
// file that exists) and the daemon lives on.
//
// One target per backing filesystem; DCFS_BACKING_FSTYPE (BUILD.bazel) names
// it.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>  // SEEK_SET
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::SizeIs;

// mount(2)'s filesystem type.
constexpr std::string_view kFstype = DCFS_BACKING_FSTYPE;
// A SCSI disk, as in rename_crash_test: the guest keeps the virtio slot of the
// coverage disk. sdb is TEST_TMPDIR, which holds the cache database.
constexpr std::string_view kBackingDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kSrc = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kKnown = "/d1/known";
constexpr std::string_view kKnownContents = "known\n";
constexpr std::string_view kFar = "/pad/far";
constexpr std::string_view kBootId = "/proc/sys/kernel/random/boot_id";
// Files on each side of the one the cold lookup needs, in directories made
// before it, so that its inode lies in metadata neither the mount nor the
// listing of the served root reads: btrfs numbers inodes in creation order,
// the mount reads the leaf of the highest
// (fs/btrfs/disk-io.c:btrfs_init_root_free_objectid, Linux v6.12), and before
// Linux v6.16 drop_caches frees no btrfs metadata (3649833a58b6,
// fs/btrfs/extent_io.c:alloc_extent_buffer). chosen: 3000 on each side, the
// shell's 6000 split in two; measured on Alpine's 6.12.117 btrfs only.
constexpr int kPaddingFilesPerSide = 3000;
// On xfs (Linux v6.18) a file's inode goes near its parent's
// (fs/xfs/libxfs/xfs_ialloc.c:xfs_dialloc_ag_inobt), and reading an inode reads
// its whole cluster (fs/xfs/libxfs/xfs_ialloc.c:xfs_imap,
// fs/xfs/libxfs/xfs_inode_buf.c:xfs_imap_to_bp), so reading d1 in the root
// listing could bring in the file's inode: inferred from the source and the
// layout check below, not watched. d1 first gets as many files as a chunk holds
// (fs/xfs/libxfs/xfs_format.h:XFS_INODES_PER_CHUNK), removed again. The gap of
// one chunk is the test's bound on a cluster, at most 32 inodes unless a block
// holds more (fs/xfs/libxfs/xfs_ialloc.c:xfs_ialloc_setup_geometry); the
// guest's geometry is not read, and a block of over 64 inodes would exceed it.
constexpr int kXfsInodesPerChunk = 64;

// The backing filesystem's journal commits when asked, not by its timer, so
// that the disks' write counts do not depend on how long the test ran: ext4
// and btrfs take commit=2147483 seconds (bedrock's testutil.c,
// cmd_mount_long_commit, has the bounds), ext4 also mounts without its
// background reads of block bitmaps; xfs has no such option.
constexpr std::string_view MountOptions() {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kOf = {
      {{"xfs", ""}, {"ext4", "commit=2147483,no_prefetch_block_bitmaps"}}};
  for (const auto &[fstype, options] : kOf) {
    if (fstype == kFstype) return options;
  }
  return "commit=2147483";
}

absl::Status MountBacking(const FaultDisk &disk) {
  // The guest or an earlier case may already have kSrc.
  RETURN_IF_ERROR(OkIfErrno(Mkdir(kSrc), EEXIST));
  std::string options(MountOptions());
  return BackingMount(disk.Path().c_str(), kSrc, std::string(kFstype).c_str(),
                      0, options.empty() ? nullptr : options.c_str());
}

absl::Status MakePadding(std::string_view dir, int files) {
  for (int i = 0; i < files; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", i)));
  }
  return absl::OkStatus();
}

// The errno of a stat of `path`, 0 if it answered.
int StatErrno(std::string_view path) {
  return StatusToErrno(BackingFstatat(DirFd::Cwd(), path, 0).status());
}

// The errno of a stat of `path` that dcfs answers: the kernel is not to use the
// attributes it holds, which it keeps when a change fails.
int StatErrnoFromDcfs(std::string_view path) {
  return StatusToErrno(
      BackingStatx(DirFd::Cwd(), path, AT_STATX_FORCE_SYNC, STATX_BASIC_STATS)
          .status());
}

class FaultLookupTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(disk_, FaultDisk::Wrap("fbacking", kBackingDisk));
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
    // The guest or an earlier case may already have kMnt.
    ASSERT_THAT(OkIfErrno(Mkdir(kMnt), EEXIST), IsOk());
  }

  void TearDown() override {
    // Plain unmounts: the disk is removed after them, and a lazy unmount
    // would leave it busy.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    if (backing_mounted_) EXPECT_THAT(BackingUmount2(kSrc, 0), IsOk());
  }

  // Serves the backing with a new cache `db`, which has listed the root alone.
  // The backing is mounted afresh, so that nothing below has been read.
  void ServeAfresh(std::string_view db) {
    if (mount_ != nullptr) ASSERT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    backing_mounted_ = false;
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = std::string(kSrc),
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat(TestTmp(), db)}));
    ASSERT_THAT(ListDirectory(kMnt), IsOk());
  }

  absl_nullable std::unique_ptr<FaultDisk> disk_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  bool backing_mounted_ = false;
};

// Makes the layout the cold lookup needs on the mounted backing filesystem
// (the comments at kPaddingFilesPerSide and kXfsInodesPerChunk) and syncs it,
// once: the tests share the disk.
void MakeLayout() {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  if (StatErrno(backing_known) == 0) return;
  for (std::string_view dir : {"/d1", "/pad", "/pad2", "/native"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(kSrc, dir)), IsOk());
  }
  ASSERT_THAT(MakePadding(absl::StrCat(kSrc, "/pad"), kPaddingFilesPerSide),
              IsOk());
  // MountOverANameTest's, far from the root's inode.
  ASSERT_THAT(Mkdir(absl::StrCat(kSrc, kFar)), IsOk());
  std::string d1_dir = absl::StrCat(kSrc, "/d1");
  ASSERT_THAT(MakePadding(d1_dir, kXfsInodesPerChunk), IsOk());
  ASSERT_THAT(WriteFile(backing_known, kKnownContents), IsOk());
  for (int i = 0; i < kXfsInodesPerChunk; ++i) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), absl::StrCat(d1_dir, "/", i), 0),
                IsOk());
  }
  ASSERT_THAT(MakePadding(absl::StrCat(kSrc, "/pad2"), kPaddingFilesPerSide),
              IsOk());
  syscalls::sync();
  ASSERT_OK_AND_ASSIGN(struct stat d1, BackingFstatat(DirFd::Cwd(), d1_dir, 0));
  ASSERT_OK_AND_ASSIGN(struct stat known,
                       BackingFstatat(DirFd::Cwd(), backing_known, 0));
  ASSERT_GE(
      std::max(known.st_ino, d1.st_ino) - std::min(known.st_ino, d1.st_ino),
      static_cast<ino_t>(kXfsInodesPerChunk))
      << "the file's inode may share d1's xfs inode chunk";
}

TEST_F(FaultLookupTest, AReadErrorOfAColdLookupGoesBackAndIsNotRecorded) {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  std::string served_known = absl::StrCat(kMnt, kKnown);
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  // Mounted afresh, so that the backing filesystem's own caches hold nothing
  // of what the cold lookup below must read from the disk.
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  backing_mounted_ = false;
  ASSERT_THAT(MountBacking(*disk_), IsOk());
  backing_mounted_ = true;

  // No periodic sync point: the quiet kernel's periodic writeback is off,
  // and dcfs's with it (pinned for a noisy guest too).
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_OK_AND_ASSIGN(
      mount_,
      StartDcfsMount({.source = std::string(kSrc),
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(TestTmp(), "/dcfs.db")}));
  ASSERT_THAT(ListDirectory(kMnt), IsOk());

  ASSERT_THAT(DropCachesQuiesced(kSrc), IsOk());
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  // The same lookup on the backing filesystem first: the case needs one that
  // meets a failing read. A backing filesystem that answers it from memory
  // would have dcfs, which asks it, answer too, and rightly. A failed read
  // caches no answer, so dcfs's lookup after it meets the failure again.
  EXPECT_EQ(StatErrno(backing_known), EIO)
      << "the backing filesystem's own stat, with every read failing: one "
         "that answered holds what the lookup needs in memory, so no read "
         "fails";
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  EXPECT_EQ(StatErrno(served_known), EIO)
      << "dcfs's stat, with every backing read failing";
  EXPECT_THAT(mount_->Running(), IsOk()) << "the read error killed the daemon";

  ASSERT_THAT(disk_->Heal(), IsOk());
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat healed,
                       BackingFstatat(DirFd::Cwd(), served_known, 0));
  EXPECT_EQ(healed.st_size, static_cast<off_t>(kKnownContents.size()))
      << "the lookup after the heal: the failed lookup was recorded";
  EXPECT_THAT(ListDirectory(absl::StrCat(kMnt, "/d1")),
              IsOkAndHolds(ElementsAre("known")));
  EXPECT_THAT(mount_->Running(), IsOk()) << "the daemon died after the heal";
}

// The names in the directory `path` with their inode numbers, or the error that
// ends the listing.
absl::StatusOr<absl::btree_map<std::string, uint64_t>> Entries(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY));
  absl::btree_map<std::string, uint64_t> entries;
  constexpr size_t kBufferBytes = 4096;  // chosen: room for /d1's entries
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) return entries;
    RETURN_IF_ERROR(ForEachDirent(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](uint64_t ino, std::string_view name) { entries[name] = ino; }));
  }
}

constexpr mode_t kFileMode = 0644;

// A listing reads no inode of the files it names, so one that cannot be read
// is listed all the same, natively and through dcfs: also where dcfs does not
// know the attributes, which the kernel asks for with the names (READDIRPLUS).
TEST_F(FaultLookupTest, AListingNamesAFileWhoseInodeCannotBeRead) {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  std::string served_known = absl::StrCat(kMnt, kKnown);
  std::string backing_dir = absl::StrCat(kSrc, "/d1");
  std::string served_dir = absl::StrCat(kMnt, "/d1");
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  MountSpec options = {.source = std::string(kSrc),
                       .mountpoint = std::string(kMnt),
                       .cache_db = absl::StrCat(TestTmp(), "/listing.db")};
  // dcfs learns the names in a run before, and the backing is then mounted
  // afresh, so that nothing has read the file's inode since (as in
  // MountOverANameTest).
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount(options));
  ASSERT_THAT(ListDirectory(served_dir), IsOkAndHolds(ElementsAre("known")));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  backing_mounted_ = false;
  ASSERT_THAT(MountBacking(*disk_), IsOk());
  backing_mounted_ = true;
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount(options));

  // The directory's own blocks are in memory; the file's inode is not.
  ASSERT_THAT(Entries(backing_dir), IsOk());
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  // The change fails, and leaves the attributes unknown to dcfs.
  EXPECT_EQ(
      StatusToErrno(BackingFchmodat(DirFd::Cwd(), served_known, kFileMode, 0)),
      EIO);

  EXPECT_EQ(StatErrnoFromDcfs(served_known), EIO)
      << "dcfs knows the attributes still";

  ASSERT_OK_AND_ASSIGN(auto native, Entries(backing_dir));
  EXPECT_THAT(native, SizeIs(1));
  EXPECT_EQ(StatErrno(backing_known), EIO)
      << "the inode was in memory: this case needs one that is read";
  EXPECT_THAT(Entries(served_dir), IsOkAndHolds(native));
  EXPECT_EQ(StatErrnoFromDcfs(served_known), EIO)
      << "the listing told dcfs what cannot be read";
  EXPECT_THAT(mount_->Running(), IsOk());
  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_EQ(StatErrnoFromDcfs(served_known), 0);
}

// So is one of a directory that dcfs has not listed yet: its probe fails, which
// is nothing the listing has to say (F3126).
TEST_F(FaultLookupTest, AFirstListingNamesAFileWhoseInodeCannotBeRead) {
  std::string backing_known = absl::StrCat(kSrc, kKnown);
  std::string served_known = absl::StrCat(kMnt, kKnown);
  std::string backing_dir = absl::StrCat(kSrc, "/d1");
  std::string served_dir = absl::StrCat(kMnt, "/d1");
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_NO_FATAL_FAILURE(ServeAfresh("/first.db"));

  // The directory's own blocks are in memory; the file's inode is not.
  ASSERT_THAT(Entries(backing_dir), IsOk());
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_OK_AND_ASSIGN(auto native, Entries(backing_dir));
  EXPECT_THAT(native, SizeIs(1));
  EXPECT_EQ(StatErrno(backing_known), EIO)
      << "the inode was in memory: this case needs one that is read";
  EXPECT_THAT(Entries(served_dir), IsOkAndHolds(native));
  EXPECT_EQ(StatErrno(served_known), EIO);
  EXPECT_THAT(mount_->Running(), IsOk());
  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_THAT(Entries(served_dir), IsOkAndHolds(native));
  EXPECT_EQ(StatErrno(served_known), 0);
}

// What getdents64 gives of `dir` from its start: the names, "." and ".." too,
// and the error in place of the end, or 0.
struct NamesAndError {
  std::vector<std::string> names;
  int error = 0;
};
NamesAndError ListOpen(const FileDescriptor &dir) {
  NamesAndError listing;
  // As dcfs reads (dcfs/backing.cc, kDirentBufferBytes). btrfs gathers a
  // page of names before it gives any and drops those of the page in which a
  // read fails, so how many come before the error depends on where each call
  // begins (fs/btrfs/inode.c:btrfs_real_readdir, Linux v7.3).
  constexpr size_t kBufferBytes = size_t{64} * 1024;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    absl::StatusOr<ssize_t> n = BackingGetdents64(dir, buf.data(), buf.size());
    if (!n.ok() || *n == 0) {
      listing.error = StatusToErrno(n.status());
      std::ranges::sort(listing.names);
      return listing;
    }
    EXPECT_THAT(ForEveryDirent(
                    std::span<const char>(buf).first(static_cast<size_t>(*n)),
                    [&](const Dirent &dirent) {
                      listing.names.emplace_back(dirent.name);
                    }),
                IsOk());
  }
}

// A directory that cannot be read, or not all of it, gives what its filesystem
// can and then the error: dcfs, which has not listed it, says the same.
TEST_F(FaultLookupTest, ADirectoryThatCannotBeReadIsListedAsNatively) {
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  for (bool first_part : {false, true}) {
    SCOPED_TRACE(first_part);
    ASSERT_NO_FATAL_FAILURE(
        ServeAfresh(absl::StrCat("/unreadable", first_part, ".db")));
    {
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor native,
          BackingOpenat(DirFd::Cwd(), absl::StrCat(kSrc, "/pad"), O_RDONLY));
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor served,
          BackingOpenat(DirFd::Cwd(), absl::StrCat(kMnt, "/pad"), O_RDONLY));
      if (first_part) {
        constexpr size_t kAFewNames = 1024;
        std::vector<char> buf(kAFewNames);
        ASSERT_THAT(BackingGetdents64(native, buf.data(), buf.size()), IsOk());
        ASSERT_THAT(BackingLseek(native, 0, SEEK_SET), IsOk());
      }
      ASSERT_THAT(disk_->ErrorReads(), IsOk());
      NamesAndError natively = ListOpen(native);
      LOG(INFO) << "natively " << natively.names.size() << " names, then "
                << ErrnoToErrorName(natively.error);
      NamesAndError listed = ListOpen(served);
      EXPECT_EQ(listed.error, natively.error);
      EXPECT_THAT(listed.names, ElementsAreArray(natively.names));
      EXPECT_THAT(mount_->Running(), IsOk());
    }
    ASSERT_THAT(disk_->Heal(), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor healed,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(kMnt, "/pad"), O_RDONLY));
    NamesAndError whole = ListOpen(healed);
    EXPECT_EQ(whole.error, 0);
    // The padding, kFar, "." and "..".
    EXPECT_THAT(whole.names, SizeIs(kPaddingFilesPerSide + 3));
  }
}

// The daemon dies after a change of a file, and the next one starts while the
// file cannot be read: its handle through dcfs works again once the disk does,
// as the backing's own (ProbeRecoveredRow, dcfs/backing.cc).
TEST_F(FaultLookupTest, AFileNotReadAtAStartKeepsItsHandle) {
  std::string served_known = absl::StrCat(kMnt, kKnown);
  auto handle_of = [](const std::string &path) -> absl::StatusOr<FileHandle> {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::Cwd(), path, O_PATH));
    return FileHandle::FromFd(fd);
  };
  auto open = [](std::string_view root, const FileHandle &handle) {
    absl::StatusOr<FileDescriptor> mount =
        BackingOpenat(DirFd::Cwd(), root, O_RDONLY | O_DIRECTORY);
    if (!mount.ok()) return mount.status();
    return handle.OpenOn(*mount, O_RDONLY).status();
  };
  MountSpec spec = {.source = std::string(kSrc),
                    .mountpoint = std::string(kMnt),
                    .cache_db = absl::StrCat(TestTmp(), "/unread.db")};
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(FileHandle native,
                       handle_of(absl::StrCat(kSrc, kKnown)));
  ASSERT_OK_AND_ASSIGN(FileHandle served, handle_of(served_known));
  ASSERT_THAT(open(kMnt, served), IsOk());
  ASSERT_THAT(syscalls::chmod(served_known, kFileMode), IsOk());
  ASSERT_THAT(mount_->Crash(), IsOk());
  mount_.reset();
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  backing_mounted_ = false;
  ASSERT_THAT(MountBacking(*disk_), IsOk());
  backing_mounted_ = true;

  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount(spec));
  ASSERT_EQ(StatusToErrno(open(kSrc, native)), ESTALE) << "it was in memory";
  EXPECT_EQ(StatusToErrno(open(kMnt, served)), ESTALE);
  ASSERT_THAT(disk_->Heal(), IsOk());

  EXPECT_THAT(open(kSrc, native), IsOk());
  EXPECT_THAT(open(kMnt, served), IsOk());
  EXPECT_THAT(handle_of(served_known), IsOkAndHolds(served));
  EXPECT_THAT(ReadFileToString(served_known),
              IsOkAndHolds(std::string(kKnownContents)));
}

// fsck.dcfs --with-source says what it could not read, and takes none of it for
// gone or changed.
TEST_F(FaultLookupTest, FsckTakesWhatItCannotReadForNoDifference) {
  ASSERT_NO_FATAL_FAILURE(MakeLayout());
  std::string cache = absl::StrCat(TestTmp(), "/fsck.db");
  ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount({.source = std::string(kSrc),
                                               .mountpoint = std::string(kMnt),
                                               .cache_db = cache}));
  ASSERT_THAT(ListTree(kMnt), IsOk());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
  backing_mounted_ = false;
  ASSERT_THAT(MountBacking(*disk_), IsOk());
  backing_mounted_ = true;
  // The root's own blocks are in memory; most of what is below it is not.
  ASSERT_THAT(Entries(kSrc), IsOk());

  std::vector<std::string> argv = {"fsck.dcfs",
                                   "-n",
                                   "--with-source",
                                   "-o",
                                   absl::StrCat("cache_db=", cache),
                                   std::string(kSrc)};
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun failing,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  ASSERT_THAT(disk_->Heal(), IsOk());
  // fsck(8)'s operational error, and no error left uncorrected (4).
  EXPECT_EQ(WEXITSTATUS(failing.wait_status), 8) << failing.output;
  EXPECT_THAT(failing.output,
              AllOf(HasSubstr(": could not be read: "),
                    HasSubstr("with the source: 0 differences, ")));

  ASSERT_OK_AND_ASSIGN(ProgramRun healed,
                       RunProgram(kDcfsBinary, argv, Capture::kOutput));
  EXPECT_EQ(healed.wait_status, 0) << healed.output;
}

// The file that shows which filesystem a path leads to: the one mounted there.
constexpr std::string_view kOnTop = "on_top";

// What a mkdir(2) of `path`, a directory with a filesystem mounted on it, says,
// and whether that is still there: a kernel that asks again for the name, as it
// does for a create, detaches what is mounted on it when it gets no answer
// (fs/namei.c:lookup_dcache, fs/dcache.c:d_invalidate, Linux v7.3).
std::string MkdirOverAMount(std::string_view path) {
  std::string made = ErrnoToErrorName(StatusToErrno(Mkdir(path)));
  bool mounted = StatErrno(absl::StrCat(path, "/", kOnTop)) == 0;
  return absl::StrCat(made, mounted ? ", mounted" : ", DETACHED");
}

absl::Status MountOnTop(std::string_view path) {
  RETURN_IF_ERROR(BackingMount("tmpfs", path, "tmpfs", 0, nullptr));
  return WriteFile(absl::StrCat(path, "/", kOnTop));
}

// A function, not a constant: the branch it guards is built everywhere.
bool OnBtrfs() { return kFstype == "btrfs"; }

// Makes the subvolume `name` in `dir`.
absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  struct btrfs_ioctl_vol_args args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

// The snapshot kSnapshot of a subvolume that held another one, kFar's sub,
// whose place in the snapshot is an empty directory (fs/btrfs/inode.c:
// new_simple_dir). kFar is among padding as in MakeLayout.
constexpr std::string_view kSnapshot = "/src/snapshot";
absl::Status MakeSnapshotWithAPlaceholder() {
  constexpr std::string_view kOrigin = "/src/origin";
  constexpr std::string_view kName = "snapshot";
  RETURN_IF_ERROR(MakeSubvolume(kSrc, "origin"));
  for (std::string_view dir :
       {std::string_view("/pad"), kFar, std::string_view("/pad2")}) {
    std::string path = absl::StrCat(kOrigin, dir);
    RETURN_IF_ERROR(Mkdir(path));
    if (dir != kFar) RETURN_IF_ERROR(MakePadding(path, kPaddingFilesPerSide));
  }
  RETURN_IF_ERROR(MakeSubvolume(absl::StrCat(kOrigin, kFar), "sub"));
  btrfs_ioctl_vol_args_v2 args = {};
  kName.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor from,
                   BackingOpenat(DirFd::Cwd(), kOrigin, O_RDONLY));
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), kSrc, O_RDONLY));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

// A mounted name whose object's attributes dcfs does not know, and cannot read
// or cannot record. Everything else is answered from the cache.
class MountOverANameTest : public FaultLookupTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultLookupTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(MakeLayout());
    if (OnBtrfs() && StatErrno(kSnapshot) != 0) {
      ASSERT_THAT(MakeSubvolume(kSrc, "sub"), IsOk());
      ASSERT_THAT(MakeSnapshotWithAPlaceholder(), IsOk());
    }
    ASSERT_THAT(Mkdir(cache_dir_), IsOk());
    ASSERT_THAT(
        BackingMount("tmpfs", cache_dir_, "tmpfs", 0, cache_options_.c_str()),
        IsOk());
  }

  // A case that failed half way leaves nothing mounted for the next.
  void TearDown() override {
    far_ = FileDescriptor();
    backing_ = FileDescriptor();
    EXPECT_THAT(disk_->Heal(), IsOk());
    UnmountWhatIsOnTop();
    FaultLookupTest::TearDown();
    if (another_boot_) EXPECT_THAT(BackingUmount2(kBootId, 0), IsOk());
    EXPECT_THAT(BackingUmount2(cache_dir_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), cache_dir_, AT_REMOVEDIR),
                IsOk());
  }

  void StartDcfs(std::string_view source, std::vector<std::string> flags) {
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = std::string(source),
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat(cache_dir_, "/db"),
                                .flags = std::move(flags)}));
  }

  // Serves `source` with something mounted on each of `names_`, and natively on
  // native_, and no read of the backing answered any more. dcfs has kFar's
  // attributes unknown, since a create in it failed.
  //
  // kFar cannot be read only while nothing has read it since the backing was
  // mounted (btrfs before Linux v6.16 may drop its caches otherwise:
  // kPaddingFilesPerSide), so dcfs learns the names in a run before. That run
  // has no mountpoint names: a start over another mount reads what one has
  // marked. It is on another boot than the start that makes the cache, as ext4
  // has counted the failed reads of earlier cases, and is read again.
  void ServeWithFarUnknown(std::string_view source) {
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_.emplace(std::move(quiet));
    std::string served_far = absl::StrCat(kMnt, kFar);
    ASSERT_NO_FATAL_FAILURE(StartDcfs(source, {}));
    ASSERT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    ASSERT_THAT(WriteStringToFile(boot_id_, "another\n"), IsOk());
    ASSERT_THAT(
        BackingMount(boot_id_.c_str(), kBootId, nullptr, MS_BIND, nullptr),
        IsOk());
    another_boot_ = true;
    ASSERT_NO_FATAL_FAILURE(StartDcfs(source, {}));
    ASSERT_THAT(ListDirectory(served_far), IsOk());
    ASSERT_EQ(StatErrno(served_far), 0);
    for (const std::string &name : names_) {
      ASSERT_EQ(StatErrno(absl::StrCat(kMnt, name)), 0);
    }
    ASSERT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor pad,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(source, "/pad"), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(far_handle_, FileHandle::FromDirEntry(pad, "far"));
    pad = FileDescriptor();
    ASSERT_THAT(BackingUmount2(kSrc, 0), IsOk());
    backing_mounted_ = false;
    ASSERT_THAT(MountBacking(*disk_), IsOk());
    backing_mounted_ = true;

    ASSERT_NO_FATAL_FAILURE(StartDcfs(source, {"mountpoints=pad2"}));
    // What is below a mount on it, for the create and the stats.
    ASSERT_OK_AND_ASSIGN(far_, BackingOpenat(DirFd::Cwd(), served_far, O_PATH));
    std::vector<std::string> paths = {native_};
    for (const std::string &name : names_) {
      paths.push_back(absl::StrCat(kMnt, name));
    }
    for (const std::string &path : paths) {
      ASSERT_THAT(MountOnTop(path), IsOk()) << path;
      on_top_.push_back(path);
    }
    ASSERT_OK_AND_ASSIGN(backing_, BackingOpenat(DirFd::Cwd(), kSrc, O_RDONLY));
    ASSERT_THAT(disk_->ErrorReads(), IsOk());
    // The open dcfs makes, natively: a failed read leaves nothing in memory.
    ASSERT_THAT(far_handle_.OpenOn(backing_, O_RDONLY), Not(IsOk()))
        << "kFar was in memory: something had read it";
    ASSERT_EQ(CreateInFar(), "EIO");
    ASSERT_EQ(FarAsDcfsHasIt(), "EIO");
  }

  // What a create in kFar says.
  std::string CreateInFar() {
    return ErrnoToErrorName(StatusToErrno(
        BackingOpenat(far_, "new", O_CREAT | O_WRONLY, kFileMode).status()));
  }

  // What a stat of kFar says that the kernel does not answer itself. The kernel
  // holds its attributes since before the create, which changed nothing.
  std::string FarAsDcfsHasIt() {
    return ErrnoToErrorName(StatusToErrno(
        BackingStatx(far_, "", AT_EMPTY_PATH | AT_STATX_FORCE_SYNC,
                     STATX_BASIC_STATS)
            .status()));
  }

  void UnmountWhatIsOnTop() {
    for (const std::string &path : std::exchange(on_top_, {})) {
      EXPECT_THAT(BackingUmount2(path, 0), IsOk()) << path;
    }
  }

  // ... and a stat of kFar says `far_errno` after it.
  void ExpectEachMountOutlivesAMkdir(std::string_view far_errno) {
    EXPECT_EQ(MkdirOverAMount(native_), "EEXIST, mounted") << "natively";
    for (const std::string &name : names_) {
      EXPECT_EQ(MkdirOverAMount(absl::StrCat(kMnt, name)), "EEXIST, mounted")
          << name;
    }
    // What is below them is asked for after this.
    UnmountWhatIsOnTop();
    EXPECT_EQ(ErrnoToErrorName(StatusToErrno(BackingFstat(far_).status())),
              far_errno);
  }

  std::vector<std::string> names_ = {std::string(kFar), "/pad2"};
  std::string native_ = absl::StrCat(kSrc, "/native");
  // The paths with something mounted on them now.
  std::vector<std::string> on_top_;
  // The cache's disk: a tmpfs, which frees no block later than it is freed,
  // where a journal gives some back at its next commit.
  std::string cache_options_ = "size=16m";
  std::string cache_dir_ = absl::StrCat(TestTmp(), "/cache");
  std::string boot_id_ = absl::StrCat(TestTmp(), "/boot_id");
  bool another_boot_ = false;
  FileDescriptor far_;
  // The backing's root, and kFar's handle on it.
  FileDescriptor backing_;
  FileHandle far_handle_;
  std::optional<QuietWriteback> quiet_;
};

TEST_F(MountOverANameTest, OutlivesAMkdirOfItWithTheBackingsReadsFailing) {
  if (OnBtrfs()) names_.emplace_back("/sub");
  ASSERT_NO_FATAL_FAILURE(ServeWithFarUnknown(kSrc));
  // The mkdir's LOOKUP met the failure, and what it answered serves nobody.
  ExpectEachMountOutlivesAMkdir("EIO");
}

// A subvolume at a name of mountpoints=, which dcfs holds nothing of: its
// LOOKUP reads nothing, so what is mounted on it stays.
TEST_F(MountOverANameTest, OutlivesAMkdirOfASetNameThatIsASubvolume) {
  if (!OnBtrfs()) GTEST_SKIP() << "needs a btrfs subvolume";
  std::string served = absl::StrCat(kMnt, "/sub");
  std::string raw = absl::StrCat(kSrc, "/sub");
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_NO_FATAL_FAILURE(StartDcfs(kSrc, {"mountpoints=sub"}));
  ASSERT_THAT(MountOnTop(served), IsOk());
  on_top_.push_back(served);
  ASSERT_THAT(DropCachesQuiesced(kSrc), IsOk());
  ASSERT_THAT(disk_->ErrorReads(), IsOk());
  ASSERT_THAT(DropCaches(kSrc), IsOk());
  int natively = StatErrno(raw);
  // Before Linux v6.16 a drop frees no btrfs metadata (kPaddingFilesPerSide),
  // and what the start of dcfs read stays readable.
  ASSERT_OK_AND_ASSIGN(bool drop_frees_it, KernelIsAtLeast(6, 16));
  if (drop_frees_it) ASSERT_EQ(natively, EIO) << "it was in memory";
  EXPECT_EQ(MkdirOverAMount(served), "EEXIST, mounted");
  UnmountWhatIsOnTop();
  EXPECT_EQ(StatErrno(served), natively);
  ASSERT_THAT(disk_->Heal(), IsOk());
  EXPECT_EQ(StatErrno(served), 0);
}

// A snapshot's placeholder is looked up at each walk, and made from its
// parent's attributes (DirCacheFS::PlaceholderAttr).
TEST_F(MountOverANameTest, OutlivesAWalkOfAPlaceholderWithItsParentUnreadable) {
  if (!OnBtrfs()) GTEST_SKIP() << "needs a btrfs snapshot";
  names_ = {absl::StrCat(kFar, "/sub")};
  ASSERT_NO_FATAL_FAILURE(ServeWithFarUnknown(kSnapshot));
  // The kernel walks through kFar by the attributes it holds, to the
  // placeholder.
  ExpectEachMountOutlivesAMkdir("OK");
}

// The backing answers again, and dcfs cannot record what it says. No LOOKUP
// fails for that: kFar's attributes are read again for each and answered as
// they are, unrecorded, so the kernel has no error to detach a mount at. Only a
// change fails, which dcfs records before it makes it.
TEST_F(MountOverANameTest, OutlivesAMkdirOfItWithTheCachesDiskFull) {
  if (OnBtrfs()) names_.emplace_back("/sub");
  ASSERT_NO_FATAL_FAILURE(ServeWithFarUnknown(kSrc));
  ASSERT_THAT(disk_->Heal(), IsOk());
  // So the handle was right, and its open failed for the disk alone.
  ASSERT_THAT(far_handle_.OpenOn(backing_, O_RDONLY), IsOk());
  // Every block, the last ones by ever smaller writes. A record is a frame of
  // SQLite's WAL at its end, longer than a page (https://sqlite.org/
  // fileformat2.html, "WAL Frame Format"), so it needs one more block.
  constexpr size_t kChunk = size_t{1} << 20;
  std::string filler = absl::StrCat(cache_dir_, "/filler");
  ASSERT_THAT(WriteFile(filler), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fill,
                       BackingOpenat(DirFd::Cwd(), filler, O_WRONLY));
  std::string chunk(kChunk, 'f');
  while (!chunk.empty()) {
    if (!BackingWrite(fill, chunk.data(), chunk.size()).ok()) {
      chunk.resize(chunk.size() / 2);
    }
  }
  fill = FileDescriptor();
  // The disk is full before the mkdirs and still after them: any record needs
  // a block, as the create's does, so none was made in between.
  ASSERT_EQ(CreateInFar(), "ENOSPC");
  ASSERT_EQ(FarAsDcfsHasIt(), "OK");
  ExpectEachMountOutlivesAMkdir("OK");
  EXPECT_EQ(CreateInFar(), "ENOSPC");
}

}  // namespace
}  // namespace dcfs
