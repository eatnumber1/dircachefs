// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync that dcfs promises (DCFS_IOC_SYNC) says of a COMMIT that the
// server of an NFS backing refuses, beside what a syncfs of the client's own
// mount says. The COMMIT is under way when the sync begins, so one syncfs is
// enough here; that dcfs makes two, and is told by the second, is for
// dir_cache_fs_test (AFreshStartOnNfsSyncsTheSourceTwice and
// WhatDcfsPromisesOnNfsNeedsTwoSyncfs). dcfs is served by a thread of the test,
// as the daemon refuses NFS as a source for now.
#include <fcntl.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/failing_commit.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

class NfsSyncTest : public Cthon04Test {
 protected:
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    Cthon04Test::TearDown();
  }
  absl_nullable std::unique_ptr<InProcessMount> mount_;
};

TEST_F(NfsSyncTest, ASyncThatDcfsPromisesHearsOfARefusedCommit) {
  constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdb";
  std::string linear = absl::StrCat(kDisk, " 0");
  // The kernel's own name of the disk is in probe order: it may be sda.
  ASSERT_OK_AND_ASSIGN(std::string node, syscalls::readlink(kDisk));
  ASSERT_OK_AND_ASSIGN(uint64_t sectors,
                       DiskSectors(absl::StripPrefix(node, "/dev/")));
  ASSERT_OK_AND_ASSIGN(DmDevice disk,
                       DmDevice::Create("commits", sectors, "linear", linear));
  ServedDisk server{
      .disk = disk, .backing = std::string(kDisk), .sectors = sectors};
  ASSERT_THAT(EnterDebian(), IsOk());
  // nfsd holds it until the guest ends.
  ASSERT_THAT(
      BackingMount(disk.path().c_str(), Outside(kSrc), "ext4", 0, nullptr),
      IsOk());
  std::string served = Outside(absl::StrCat(kSrc, "/f"));
  ASSERT_THAT(WriteFile(served, "of one page"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor on_server,
                       BackingOpenat(DirFd::kCwd, served, O_RDONLY));
  ASSERT_THAT(BackingFsync(on_server), IsOk());
  ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
  ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                        "rw,fsid=0,no_subtree_check,no_root_squash",
                        absl::StrCat("127.0.0.1:", kSrc)}),
              IsOk());
  ASSERT_THAT(
      InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                  "127.0.0.1:/", kNfs))),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      mount_,
      InProcessMount::Start(Outside(kNfs), Outside(kMnt), "/cache/dcfs.db"));

  ASSERT_OK_AND_ASSIGN(FileDescriptor natively,
                       BackingOpenat(DirFd::kCwd, Outside(kNfs), O_RDONLY));
  std::string file = absl::StrCat(kMnt, "/f");
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, Outside(file), O_RDWR));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor on_client,
      BackingOpenat(DirFd::kCwd, Outside(absl::StrCat(kNfs, "/f")), O_RDONLY));
  EXPECT_THAT(FailTheCommitUnder(
                  server, served, fd, on_client,
                  [&fd] { return BackingIoctl<kDcfsIocSync>(fd).status(); }),
              IsOkAndHolds(EIO));
  EXPECT_EQ(StatusToErrno(BackingSyncfs(natively)), EIO);
  // Each is told once.
  ASSERT_THAT(disk.Switch("linear", linear), IsOk());
  EXPECT_THAT(BackingIoctl<kDcfsIocSync>(fd), IsOk());
  EXPECT_THAT(BackingSyncfs(natively), IsOk());
}

}  // namespace
}  // namespace dcfs
