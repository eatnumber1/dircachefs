// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What ext4, xfs and btrfs each answer natively to FITRIM (discard of the
// free space) and to FS_IOC_GETFSLABEL and FS_IOC_SETFSLABEL, pinned: the
// answers dcfs forwards these to the backing filesystem to give (russ,
// 2026-12-11: "Behave like the backing"; docs/design.md, "copy_file_range,
// reflinks, ioctls and O_TMPFILE"), so that a kernel that changes one is
// noticed here.
//
// Citations are path:function in Linux v7.3-rc7, the same in v6.12 (the
// minimum kernel); the guest runs our 6.18, and these tests are the
// check that it agrees:
// - FITRIM: fs/ext4/ioctl.c:__ext4_ioctl with fs/ext4/mballoc.c:
//   ext4_trim_fs, fs/xfs/xfs_discard.c:xfs_ioc_trim, and fs/btrfs/ioctl.c:
//   btrfs_ioctl_fitrim with fs/btrfs/extent-tree.c:btrfs_trim_fs. Each asks
//   capable(CAP_SYS_ADMIN) first, then whether a device takes discards
//   (EOPNOTSUPP if none does), then checks the range. None of them asks for
//   write access to the mount.
// - The label: fs/ext4/ioctl.c:ext4_ioctl_getlabel and ext4_ioctl_setlabel,
//   fs/xfs/xfs_ioctl.c:xfs_ioc_getlabel and xfs_ioc_setlabel, and
//   fs/btrfs/ioctl.c:btrfs_ioctl_get_fslabel and btrfs_ioctl_set_fslabel.
//   A set asks capable(CAP_SYS_ADMIN), refuses a label longer than the
//   filesystem keeps with EINVAL, and then takes write access to the mount
//   of the descriptor (mnt_want_write_file: EROFS on a read-only one); a get
//   asks for nothing. A get copies to the caller only the filesystem's own
//   label size, not FSLABEL_MAX bytes: ext4 17, xfs 13 (each its label and a
//   NUL), btrfs the label alone, without its NUL.
//
// Run in the guest as a qemu_cc_test on the test's own disk (vdb, mounted
// at TestTmp(); test/qemu/BUILD.bazel "kernel_facts_trim_label_test"), with
// no dcfs. The guest's virtio-blk disks take discards (QEMU's virtio-blk
// "discard" property, on by default), so a trim succeeds; the disk without
// discard support is a second one, vdc, with its queue's discard_max_bytes
// set to 0 (trim_label_probes.h). Nothing here waits for a time.

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/trim_label_probes.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Eq;
using ::testing::Le;

// The test's disk, and the disk of the same filesystem whose discard
// support the tests take away (test/qemu/BUILD.bazel; trim_label_probes.h
// says why one of its own), mounted on kNoDiscardDir.
constexpr std::string_view kDisk = "vdb";
constexpr std::string_view kNoDiscardDisk = "vdc";
constexpr std::string_view kNoDiscardDir = "/tmp/nodiscard";
// A sub-range: 1 MiB, more than a block of any of the three.
constexpr uint64_t kSubRange = uint64_t{1} << 20;
// chosen: a length below every block size the three use (4 KiB here).
constexpr uint64_t kBelowABlock = 512;
// chosen: a label every filesystem keeps.
constexpr std::string_view kLabel = "dcfs";

// The longest label each filesystem keeps: EXT4_LABEL_MAX (fs/ext4/ext4.h),
// the size of xfs's sb_fname (XFSLABEL_MAX, fs/xfs/libxfs/xfs_format.h), and
// BTRFS_LABEL_SIZE - 1 (include/uapi/linux/btrfs_tree.h).
constexpr size_t kExt4LabelMax = 16;
constexpr size_t kXfsLabelMax = 12;
constexpr size_t kBtrfsLabelMax = 255;
// The unit of /sys/block/<disk>/size (block/genhd.c:part_size_show).
constexpr uint64_t kSectorBytes = 512;

// What each filesystem keeps of a label, and what its get copies out.
struct LabelLimits {
  // The longest label it keeps.
  size_t max;
  // How many bytes a get of `label` copies to the caller.
  size_t Copied(std::string_view label) const {
    return copies_nul_padded ? max + 1 : label.size();
  }
  bool copies_nul_padded;
};

class TrimLabelFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
    fs_type_ = static_cast<uint32_t>(fs.f_type);
    ASSERT_TRUE(fs_type_ == EXT4_SUPER_MAGIC || fs_type_ == XFS_SUPER_MAGIC ||
                fs_type_ == BTRFS_SUPER_MAGIC)
        << "vdb is not ext4, xfs or btrfs: " << fs_type_;
    // btrfs turns on discard=async by itself on a disk that takes discards
    // (fs/btrfs/super.c:set_device_specific_options), and its background
    // discarder takes a free extent out of the free space while it discards
    // it, 120 s after queueing it (fs/btrfs/discard.c: BTRFS_DISCARD_DELAY):
    // a FITRIM then would count fewer bytes by the clock. nodiscard turns it
    // off, and a remount to it cancels the queued work and waits for the
    // running one (fs/btrfs/super.c:btrfs_reconfigure calls
    // fs/btrfs/discard.c:btrfs_discard_cleanup).
    if (fs_type_ == BTRFS_SUPER_MAGIC) {
      ASSERT_THAT(
          BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, "nodiscard"),
          IsOk());
    }
    ASSERT_OK_AND_ASSIGN(root_, OpenRoot());
    ASSERT_OK_AND_ASSIGN(
        std::string sectors,
        ReadFileToString(absl::StrCat("/sys/block/", kDisk, "/size")));
    uint64_t n = 0;
    ASSERT_TRUE(absl::SimpleAtoi(sectors, &n)) << sectors;
    disk_bytes_ = n * kSectorBytes;
  }

  void TearDown() override {
    // Whatever a test changed comes back for the next one.
    if (no_discard_mounted_) {
      EXPECT_THAT(BackingUmount2(kNoDiscardDir, 0), IsOk());
    }
    if (read_only_) {
      EXPECT_THAT(
          BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, nullptr),
          IsOk());
    }
  }

  static absl::StatusOr<FileDescriptor> OpenRoot() {
    return BackingOpenat(DirFd::kCwd, TestTmp(),
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  }

  // vdc, without discard support, mounted on kNoDiscardDir.
  void MountWithoutDiscard() {
    ASSERT_THAT(TakeDiscardAway(kNoDiscardDisk), IsOk());
    std::string_view fstype = FilesystemType(fs_type_);
    ASSERT_THAT(
        MountDisk(absl::StrCat("/dev/", kNoDiscardDisk), fstype, kNoDiscardDir,
                  fs_type_ == BTRFS_SUPER_MAGIC ? "nodiscard" : ""),
        IsOk());
    no_discard_mounted_ = true;
  }

  void RemountReadOnly() {
    ASSERT_THAT(BackingMount(nullptr, TestTmp(), nullptr,
                             MS_REMOUNT | MS_RDONLY, nullptr),
                IsOk());
    read_only_ = true;
  }

  LabelLimits Limits() const {
    if (fs_type_ == EXT4_SUPER_MAGIC) {
      return {.max = kExt4LabelMax, .copies_nul_padded = true};
    }
    if (fs_type_ == XFS_SUPER_MAGIC) {
      return {.max = kXfsLabelMax, .copies_nul_padded = true};
    }
    return {.max = kBtrfsLabelMax, .copies_nul_padded = false};
  }

  // `fn` run as alice (no capabilities), on a descriptor of its own of
  // `dir`.
  static absl::StatusOr<std::string> AsAlice(
      absl::FunctionRef<absl::StatusOr<std::string>(const FileDescriptor &)> fn,
      std::string_view dir = TestTmp()) {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(FileDescriptor fd,
                           BackingOpenat(DirFd::kCwd, dir,
                                         O_RDONLY | O_DIRECTORY | O_CLOEXEC));
          return fn(fd);
        },
        Identity{.uid = kAliceUid, .gid = kAliceGid, .groups = {}});
  }

  uint32_t fs_type_ = 0;
  FileDescriptor root_;
  uint64_t disk_bytes_ = 0;
  bool no_discard_mounted_ = false;
  bool read_only_ = false;
};

// A trim of the whole filesystem succeeds and writes back a length no larger
// than the disk; start is left as it was.
TEST_F(TrimLabelFactsTest, AWholeTrimSucceeds) {
  ASSERT_OK_AND_ASSIGN(struct fstrim_range range, Fitrim(root_, kWholeRange));
  EXPECT_EQ(range.start, 0u);
  EXPECT_THAT(range.len, Le(disk_bytes_));
}

// After one whole trim, a repeat with nothing freed writes back the same:
// on xfs the range covered (fs/xfs/xfs_discard.c:xfs_ioc_trim); on ext4 the
// bytes discarded, 0, as it skips each group it trimmed
// (fs/ext4/mballoc.c:ext4_trim_all_free); on btrfs the bytes discarded,
// its block groups' free extents, which every FITRIM discards again
// (fs/btrfs/free-space-cache.c:trim_no_bitmap skips a trimmed one only when
// `async`), and not its unallocated space, discarded once and marked
// CHUNK_TRIMMED (fs/btrfs/extent-tree.c:btrfs_trim_free_extents). The trim
// before `first` is that one whole trim.
TEST_F(TrimLabelFactsTest, ARepeatedTrimWritesBackWhatEachFilesystemCounts) {
  ASSERT_THAT(Fitrim(root_, kWholeRange), IsOk());
  ASSERT_OK_AND_ASSIGN(struct fstrim_range first, Fitrim(root_, kWholeRange));
  ASSERT_OK_AND_ASSIGN(struct fstrim_range second, Fitrim(root_, kWholeRange));
  SCOPED_TRACE(absl::StrCat("len: ", first.len, ", ", second.len));
  if (fs_type_ == EXT4_SUPER_MAGIC) {
    EXPECT_EQ(first.len, 0u);
    EXPECT_EQ(second.len, 0u);
  } else {
    EXPECT_GT(first.len, 0u);
    EXPECT_EQ(second.len, first.len);
  }
}

// A sub-range is trimmed within itself: xfs writes back the range's length,
// ext4 and btrfs what they discarded of it.
TEST_F(TrimLabelFactsTest, ASubRangeIsTrimmedWithinItself) {
  ASSERT_OK_AND_ASSIGN(
      struct fstrim_range range,
      Fitrim(root_, {.start = 0, .len = kSubRange, .minlen = 0}));
  if (fs_type_ == XFS_SUPER_MAGIC) {
    EXPECT_EQ(range.len, kSubRange);
  } else {
    EXPECT_THAT(range.len, Le(kSubRange));
  }
}

// A length below a block is EINVAL on all three.
TEST_F(TrimLabelFactsTest, ALengthBelowABlockIsInvalid) {
  EXPECT_EQ(StatusToErrno(
                Fitrim(root_, {.start = 0, .len = kBelowABlock, .minlen = 0})
                    .status()),
            EINVAL);
}

// A minimum extent length larger than a block group (ext4: more clusters
// than a group has) or an allocation group (xfs: more than m_ag_max_usable)
// is EINVAL; btrfs takes it, discards no free extent of its block groups
// (none is that long) and still discards its unallocated space, which
// btrfs_trim_free_extents does whatever minlen says.
TEST_F(TrimLabelFactsTest, AHugeMinimumLengthIsInvalidOnExt4AndXfsOnly) {
  absl::StatusOr<struct fstrim_range> range = Fitrim(
      root_, {.start = 0, .len = kWholeRange.len, .minlen = kWholeRange.len});
  if (fs_type_ == BTRFS_SUPER_MAGIC) {
    ASSERT_THAT(range, IsOk());
    EXPECT_THAT(range->len, Le(disk_bytes_));
  } else {
    EXPECT_EQ(StatusToErrno(range.status()), EINVAL);
  }
}

// On a disk that takes no discards, a trim is EOPNOTSUPP on all three, which
// fstrim(8) reports as "the discard operation is not supported" (the
// "not supported" xfstests' _require_batched_discard looks for).
TEST_F(TrimLabelFactsTest, ADiskWithoutDiscardIsNotSupported) {
  ASSERT_NO_FATAL_FAILURE(MountWithoutDiscard());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, kNoDiscardDir,
                                     O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  EXPECT_EQ(StatusToErrno(Fitrim(fd, kWholeRange).status()), EOPNOTSUPP);
}

// Without CAP_SYS_ADMIN a trim is EPERM on all three, asked before anything
// else (so also on a disk without discard support).
TEST_F(TrimLabelFactsTest, ATrimWithoutCapSysAdminIsRefused) {
  auto trim = [](const FileDescriptor &fd) -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(Fitrim(fd, kWholeRange).status());
    return "trimmed";
  };
  EXPECT_EQ(StatusToErrno(AsAlice(trim).status()), EPERM);
  ASSERT_NO_FATAL_FAILURE(MountWithoutDiscard());
  EXPECT_EQ(StatusToErrno(AsAlice(trim, kNoDiscardDir).status()), EPERM);
}

// A read-only mount is trimmed as a writable one: no FITRIM asks for write
// access to the mount.
TEST_F(TrimLabelFactsTest, AReadOnlyMountIsTrimmed) {
  ASSERT_NO_FATAL_FAILURE(RemountReadOnly());
  ASSERT_OK_AND_ASSIGN(struct fstrim_range range, Fitrim(root_, kWholeRange));
  EXPECT_THAT(range.len, Le(disk_bytes_));
}

// A label set is the label got, and a get copies out only the filesystem's
// own label size: the rest of the caller's buffer is left as it was.
TEST_F(TrimLabelFactsTest, ASetLabelIsGotAndAGetCopiesOnlyItsOwnSize) {
  ASSERT_THAT(SetFsLabel(root_, kLabel), IsOk());
  constexpr char kFill = '\x7f';
  ASSERT_OK_AND_ASSIGN(std::string buffer, GetFsLabelBuffer(root_, kFill));
  EXPECT_EQ(buffer.substr(0, kLabel.size()), kLabel);
  size_t copied = Limits().Copied(kLabel);
  EXPECT_EQ(buffer.find(kFill), copied);
  EXPECT_EQ(buffer.find_first_not_of(kFill, copied), std::string::npos);
}

// How many bytes a get of a file's flags, xattr and version writes: the type
// that the command is for, which for FS_IOC_GETVERSION is an int and not the
// long that its number says. A byte was written if it is the same whatever it
// was before.
// No proof: tried tools/parser_proof/proof_only/harness_ioctl.cc, which runs
// dcfs's handler and no filesystem's.
TEST_F(TrimLabelFactsTest, AnIoctlWritesItsTypeAndAVersionIsAnInt) {
  std::string path = absl::StrCat(TestTmp(), "/asked");
  ASSERT_THAT(WriteFile(path, "data"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC));
  struct Case {
    std::string_view name;
    unsigned int cmd;
    size_t written;
  };
  for (const Case &c :
       {Case{
            .name = "GETFLAGS", .cmd = FS_IOC_GETFLAGS, .written = sizeof(int)},
        Case{.name = "FSGETXATTR",
             .cmd = FS_IOC_FSGETXATTR,
             .written = sizeof(struct fsxattr)},
        Case{.name = "GETVERSION",
             .cmd = FS_IOC_GETVERSION,
             .written = sizeof(int)}}) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(std::string zeros,
                         BufferAfterIoctl(file, c.cmd, "", '\0'));
    ASSERT_OK_AND_ASSIGN(std::string ones,
                         BufferAfterIoctl(file, c.cmd, "", '\xff'));
    EXPECT_EQ(zeros.substr(0, c.written), ones.substr(0, c.written));
    EXPECT_EQ(zeros.substr(c.written),
              std::string(kIoctlRoom - c.written, '\0'));
    EXPECT_EQ(ones.substr(c.written),
              std::string(kIoctlRoom - c.written, '\xff'));
  }
}

// The longest label each keeps is set; one byte more is EINVAL, and the
// label stays.
TEST_F(TrimLabelFactsTest, ALabelTooLongIsInvalid) {
  std::string longest(Limits().max, 'L');
  ASSERT_THAT(SetFsLabel(root_, longest), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string buffer, GetFsLabelBuffer(root_, '\0'));
  EXPECT_EQ(LabelOf(buffer), longest);
  EXPECT_EQ(StatusToErrno(SetFsLabel(root_, longest + "L")), EINVAL);
  ASSERT_OK_AND_ASSIGN(buffer, GetFsLabelBuffer(root_, '\0'));
  EXPECT_EQ(LabelOf(buffer), longest);
}

// Without CAP_SYS_ADMIN a set is EPERM and a get is answered.
TEST_F(TrimLabelFactsTest, ASetLabelNeedsCapSysAdminAndAGetDoesNot) {
  ASSERT_THAT(SetFsLabel(root_, kLabel), IsOk());
  auto set = [](const FileDescriptor &fd) -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(SetFsLabel(fd, "other"));
    return "set";
  };
  EXPECT_EQ(StatusToErrno(AsAlice(set).status()), EPERM);
  absl::StatusOr<std::string> got =
      AsAlice([](const FileDescriptor &fd) -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(std::string buffer, GetFsLabelBuffer(fd, '\0'));
        return LabelOf(buffer);
      });
  EXPECT_THAT(got, IsOkAndHolds(Eq(kLabel)));
}

// On a read-only mount a set is EROFS (after the capability and the length)
// and a get is answered.
TEST_F(TrimLabelFactsTest, AReadOnlyMountRefusesASetLabelOnly) {
  ASSERT_THAT(SetFsLabel(root_, kLabel), IsOk());
  ASSERT_NO_FATAL_FAILURE(RemountReadOnly());
  EXPECT_EQ(StatusToErrno(SetFsLabel(root_, "other")), EROFS);
  EXPECT_EQ(
      StatusToErrno(SetFsLabel(root_, std::string(Limits().max + 1, 'L'))),
      EINVAL);
  ASSERT_OK_AND_ASSIGN(std::string buffer, GetFsLabelBuffer(root_, '\0'));
  EXPECT_EQ(LabelOf(buffer), kLabel);
}

}  // namespace
}  // namespace dcfs
