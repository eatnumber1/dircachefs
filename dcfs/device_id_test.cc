// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/device_id.h"

#include <fcntl.h>
#include <linux/btrfs.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/subvolume.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr std::array<uint8_t, 16> kZeroUuid{};
// A UUID whose bytes all differ, so that a byte out of place is seen.
constexpr std::array<uint8_t, 16> kUuid = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                                           0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
                                           0x0d, 0x0e, 0x0f, 0xf0};

// What the database stores comes back, of either kind.
TEST(DeviceIdTest, SerializeParseRoundTrip) {
  SourceIdentity uuid;
  constexpr uint64_t kEveryByteDiffers = 0x1122334455667788ULL;
  uuid.uuid = kUuid;
  uuid.subvol_id = kEveryByteDiffers;
  SourceIdentity zeros;
  SourceIdentity nfs{.kind = SourceIdentity::Kind::kNfs};
  for (const SourceIdentity &id : {uuid, zeros, nfs}) {
    EXPECT_THAT(SourceIdentity::Parse(id.Serialize()), IsOkAndHolds(id))
        << id.ToString();
  }
}

// Any other kind or length is no identity: none at all, a UUID one byte short
// or long, one of no kind, and an NFS one with something after it.
TEST(DeviceIdTest, ParseRefusesWhatIsNoIdentity) {
  std::string uuid = SourceIdentity{}.Serialize();
  std::string nfs =
      SourceIdentity{.kind = SourceIdentity::Kind::kNfs}.Serialize();
  std::string no_kind = uuid;
  no_kind[0] = 0;
  for (const std::string &data : {std::string(), uuid.substr(1), uuid + "x",
                                  no_kind, nfs + "x", std::string(1, '\x03')}) {
    EXPECT_THAT(SourceIdentity::Parse(data),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << data.size() << " bytes";
  }
}

// As the kernel prints a uuid, with btrfs's subvolume.
TEST(DeviceIdTest, ToStringNamesTheFilesystem) {
  // BTRFS_FS_TREE_OBJECTID, which <linux/btrfs.h> does not have.
  constexpr uint64_t kTopLevelSubvolume = 5;
  SourceIdentity id;
  id.uuid = kUuid;
  EXPECT_EQ(id.ToString(), "01020304-0506-0708-090a-0b0c0d0e0ff0");
  id.subvol_id = kTopLevelSubvolume;
  EXPECT_EQ(id.ToString(), "01020304-0506-0708-090a-0b0c0d0e0ff0/subvol=5");
  EXPECT_EQ(SourceIdentity{.kind = SourceIdentity::Kind::kNfs}.ToString(),
            "NFS");
}

TEST(DeviceIdTest, Equality) {
  constexpr uint64_t kSubvolume = 7;
  constexpr uint8_t kEveryBit = 0xFF;
  SourceIdentity a;
  a.uuid = kUuid;
  a.subvol_id = kSubvolume;

  SourceIdentity b = a;
  EXPECT_EQ(a, b);

  SourceIdentity different_subvol = a;
  different_subvol.subvol_id = kSubvolume + 1;
  EXPECT_NE(a, different_subvol);

  SourceIdentity different_uuid = a;
  different_uuid.uuid[0] ^= kEveryBit;
  EXPECT_NE(a, different_uuid);

  SourceIdentity nfs = a;
  nfs.kind = SourceIdentity::Kind::kNfs;
  EXPECT_NE(a, nfs);
}

// Opens `path` O_PATH and returns the SourceIdentity IdentifySource() computes
// for it, or the failing status (including from open() itself).
absl::StatusOr<SourceIdentity> IdentifyPath(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, path, O_PATH));
  ASSIGN_OR_RETURN(IdentifiedSource source, IdentifySource(fd));
  return source.identity;
}

TEST(DeviceIdTest, GetDeviceIdRoot) {
  absl::StatusOr<SourceIdentity> id = IdentifyPath("/");
  if (!id.ok() && absl::IsUnimplemented(id.status())) {
    // Genuine filesystem-feature absence, not a bug: "/" in the test guest
    // is the initramfs rootfs, which (like tmpfs) has no UUID and so does
    // not support FS_IOC_GETFSUUID.
    GTEST_SKIP() << id.status();
  }
  ASSERT_THAT(id, IsOk());
  EXPECT_NE(id->uuid, kZeroUuid);

  // A second O_PATH fd on the same directory must yield an equal id.
  absl::StatusOr<SourceIdentity> id2 = IdentifyPath("/");
  ASSERT_THAT(id2, IsOk());
  EXPECT_EQ(*id, *id2);
}

TEST(DeviceIdTest, GetDeviceIdTestTmpDir) {
  std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
  if (!tmpdir.has_value()) {
    FAIL() << "TEST_TMPDIR must be set when running under bazel test";
  }

  // TEST_TMPDIR is backed by a real ext4 disk (see the qemu_cc_test disks=
  // attribute on this target), which always supports FS_IOC_GETFSUUID on
  // the project's kernel; no skip needed.
  absl::StatusOr<SourceIdentity> id = IdentifyPath(*tmpdir);
  ASSERT_THAT(id, IsOk());
  EXPECT_NE(id->uuid, kZeroUuid);
}

// Step 5.2: unlike ext4 and xfs (both call super_set_uuid(), verified in
// fs/ext4/super.c and fs/xfs/xfs_mount.c as of this writing), btrfs does
// not support FS_IOC_GETFSUUID at all -- no fs/btrfs/*.c file calls
// super_set_uuid(), so the kernel's generic ioctl_getfsuuid() (fs/ioctl.c)
// always returns ENOTTY for it, on every kernel version, not just this
// project's. IdentifySource() falls back to BTRFS_IOC_FS_INFO's fsid field in
// that case (see device_id.cc) -- this is a dcfs fix (not a test-only
// workaround), since BTRFS_IOC_FS_INFO's fsid is the same stable
// filesystem UUID `btrfs filesystem show`/blkid report, just reached via a
// btrfs-specific ioctl instead of the generic one. Mounts vdc (this
// target's second disk, pre-formatted btrfs by run_qemu) itself, since
// guest/init's disk0 handling only ever turns the *first* disks= entry
// into TEST_TMPDIR.
TEST(DeviceIdTest, GetDeviceIdBtrfsUsesFsInfoFallback) {
  std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
  if (!tmpdir.has_value()) {
    FAIL() << "TEST_TMPDIR must be set when running under bazel test";
  }
  std::string mnt = *tmpdir + "/btrfs_mnt";
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mnt, 0755), IsOk());
  ASSERT_THAT(BackingMount("/dev/vdc", mnt, "btrfs", 0, nullptr), IsOk());

  absl::StatusOr<SourceIdentity> id = IdentifyPath(mnt);
  ASSERT_THAT(id, IsOk()) << id.status();
  EXPECT_NE(id->uuid, kZeroUuid);
  // The root subvolume's own tree id (BTRFS_FS_TREE_OBJECTID) is always 5,
  // on every btrfs filesystem.
  EXPECT_EQ(id->subvol_id, 5u);

  // A second O_PATH fd on the same mount must yield an equal id (same
  // consistency property GetDeviceIdRoot checks for a non-btrfs fs).
  absl::StatusOr<SourceIdentity> id2 = IdentifyPath(mnt);
  ASSERT_THAT(id2, IsOk());
  EXPECT_EQ(*id, *id2);

  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

// GetSubvolumeInfo names the subvolume an inode is in: the top-level one
// (tree id 5, BTRFS_FS_TREE_OBJECTID) at the mount's root, and a subvolume
// made in it, through an O_PATH descriptor of its root, its own tree id
// (from 256, BTRFS_FIRST_FREE_OBJECTID) and a uuid btrfs drew for it.
TEST(DeviceIdTest, GetSubvolumeInfoNamesTheTreeAndUuid) {
  std::string mnt = ::testing::TempDir() + "btrfs_subvol";
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mnt, 0755), IsOk());
  ASSERT_THAT(BackingMount("/dev/vdc", mnt, "btrfs", 0, nullptr), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor top,
                       BackingOpenat(DirFd::kCwd, mnt, O_RDONLY | O_DIRECTORY));
  struct btrfs_ioctl_vol_args args = {};
  std::string_view("sv").copy(args.name, sizeof(args.name) - 1);
  ASSERT_THAT(BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(top, &args), IsOk());

  ASSERT_OK_AND_ASSIGN(SubvolumeInfo at_top, GetSubvolumeInfo(top));
  EXPECT_EQ(at_top.tree_id, 5u);
  ASSERT_OK_AND_ASSIGN(FileDescriptor sv,
                       BackingOpenat(top, "sv", O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(SubvolumeInfo info, GetSubvolumeInfo(sv));
  EXPECT_GE(info.tree_id, 256u);
  EXPECT_NE(info.uuid, kZeroUuid);
  EXPECT_NE(info.uuid, at_top.uuid);
  ASSERT_OK_AND_ASSIGN(SubvolumeInfo again, GetSubvolumeInfo(sv));
  EXPECT_EQ(again.tree_id, info.tree_id);
  EXPECT_EQ(again.uuid, info.uuid);

  sv = FileDescriptor();
  EXPECT_THAT(BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(top, &args), IsOk());
  top = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

// On another filesystem there is no subvolume: the ioctl's ENOTTY.
TEST(DeviceIdTest, GetSubvolumeInfoOffBtrfsIsEnotty) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_PATH));
  EXPECT_EQ(StatusToErrno(GetSubvolumeInfo(fd).status()), ENOTTY);
}

}  // namespace
}  // namespace dcfs
