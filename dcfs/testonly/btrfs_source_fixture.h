// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_BTRFS_SOURCE_FIXTURE_H_
#define DCFS_TESTONLY_BTRFS_SOURCE_FIXTURE_H_

#include <fcntl.h>
#include <linux/btrfs.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/clone_source.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/status.h"
#include "dcfs/subvolume.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/backing_fixture.h"
#include "gmock/gmock.h"

namespace dcfs {

// The source is a directory of a btrfs of its own (the test's disk vdc),
// read as main.cc reads it: through a clone of its mount
// (backing::CloneSource), whose root is the source, not the superblock's,
// so ".." from outside it is ENOENT (fs/namei.c:path_connected, Linux
// v6.18). "boundary" in it is a subvolume (fs/btrfs/ioctl.c:create_subvol):
// a directory with its own st_dev, as IsBoundary sees one.
class BtrfsSourceTest : public BackingTest {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_point_,
                         syscalls::mkdtemp("/tmp/boundary_btrfs_XXXXXX"));
    ASSERT_THAT(
        backing::BackingMount("/dev/vdc", mount_point_, "btrfs", 0, nullptr),
        ::absl_testing::IsOk());
    mounted_ = true;
    BackingTest::SetUp();
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenDirectory(source_));
    ASSERT_THAT(MakeSubvolume(source, "boundary").status(),
                ::absl_testing::IsOk());
  }

  // The clone holds the superblock: closed first. Unmounting the original
  // mount needs only that no reference to it is left
  // (kernel_facts_clone_test's C5). RemoveAll removes a subvolume as an
  // rmdir does (fs/btrfs/inode.c:btrfs_rmdir).
  void TearDown() override {
    BackingTest::TearDown();
    mounts_ = MountFds();
    if (mounted_) {
      EXPECT_THAT(backing::BackingUmount2(mount_point_, 0),
                  ::absl_testing::IsOk());
    }
  }

  std::string SourceParent(std::string_view /*tmpdir*/) const override {
    return mount_point_;
  }

  absl::StatusOr<FileDescriptor> OpenSource() const override {
    ASSIGN_OR_RETURN(FileDescriptor opened, OpenDirectory(source_));
    return backing::CloneSource(opened);
  }

  static absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
    return backing::BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY);
  }

  // Makes the subvolume `name` in the directory `dir`; returns the stub dcfs
  // derives for it.
  static absl::StatusOr<InodeId> MakeSubvolume(const FileDescriptor &dir,
                                               std::string_view name) {
    struct btrfs_ioctl_vol_args args = {};
    name.copy(args.name, sizeof(args.name) - 1);
    RETURN_IF_ERROR(
        backing::BackingIoctl(dir, BTRFS_IOC_SUBVOL_CREATE, &args).status());
    ASSIGN_OR_RETURN(FileDescriptor root,
                     backing::BackingOpenat(dir, name, O_PATH));
    ASSIGN_OR_RETURN(SubvolumeInfo info, GetSubvolumeInfo(root));
    ASSIGN_OR_RETURN(SubvolumeIdentity identity, DeriveSubvolumeIdentity(info));
    return StubId(identity);
  }

  // The identity dcfs derives for "boundary".
  SubvolumeIdentity Boundary() {
    absl::StatusOr<FileDescriptor> fd =
        backing::BackingOpenat(DirFd::Cwd(), Path("boundary"), O_PATH);
    EXPECT_THAT(fd, ::absl_testing::IsOk());
    absl::StatusOr<SubvolumeInfo> info = GetSubvolumeInfo(*fd);
    EXPECT_THAT(info, ::absl_testing::IsOk());
    absl::StatusOr<SubvolumeIdentity> identity = DeriveSubvolumeIdentity(*info);
    EXPECT_THAT(identity, ::absl_testing::IsOk());
    return *identity;
  }

  absl::StatusOr<backing::FoundSubvolume> Find(InodeId id) {
    return backing::FindSubvolume(ctx_, id, InterruptionPoint("a test"));
  }
  int FindErrno(InodeId id) { return StatusToErrno(Find(id).status()); }
  absl::StatusOr<InodeId> Parent(InodeId id) {
    return backing::SubvolumeParent(ctx_, id, InterruptionPoint("a test"));
  }

  std::string mount_point_;
  bool mounted_ = false;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_BTRFS_SOURCE_FIXTURE_H_
