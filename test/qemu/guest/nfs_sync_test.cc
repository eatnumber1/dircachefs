// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync that dcfs promises (DCFS_IOC_SYNC) says of a COMMIT that the
// server of an NFS backing refuses, beside what a syncfs of the client's own
// mount says. The COMMIT is under way when the sync begins, so one syncfs is
// enough here; that dcfs makes two, and is told by the second, is for
// dir_cache_fs_test (AFreshStartOnNfsSyncsTheSourceTwice and
// WhatDcfsPromisesOnNfsNeedsTwoSyncfs). And what a sync point makes of a COMMIT
// that failed when no descriptor of the file is left. dcfs is served by a
// thread of the test, as the daemon refuses NFS as a source for now.
#include <fcntl.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "dcfs/context.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/failing_commit.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The number that `sql` reads of the cache, into `rows`.
absl::Status ReadCount(Context &ctx, std::string_view sql, int &rows) {
  ASSIGN_OR_RETURN(sqlite3::Statement * st, ctx.db.Prepared(sql));
  RETURN_IF_ERROR(st->Step().status());
  rows = static_cast<int>(st->Column<int64_t>(0));
  return st->Reset();
}

class NfsSyncTest : public DcfsCthon04Test {
 protected:
  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Stop(), IsOk());
    DcfsCthon04Test::TearDown();
  }
  // The dirty rows that no sync point clears any more: of a file whose data may
  // not have been written (schema.sql, dirty.needs).
  absl::StatusOr<int> FailedRows() {
    int rows = 0;
    RETURN_IF_ERROR(mount_->Between([&](Context &ctx, const Bookkeeping &) {
      return ReadCount(ctx, "SELECT count(*) FROM dirty WHERE needs = 3", rows);
    }));
    return rows;
  }
  absl_nullable std::unique_ptr<InProcessMount> mount_;
};

TEST_F(NfsSyncTest, ASyncThatDcfsPromisesHearsOfARefusedCommit) {
  constexpr std::string_view kDisk = "/dev/dcfs-scsi/sdb";
  std::string linear = absl::StrCat(kDisk, " 0");
  // The kernel's own names of the disks differ from boot to boot.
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
  std::string late = Outside(absl::StrCat(kSrc, "/late"));
  for (const std::string &file : {served, late}) {
    ASSERT_THAT(WriteFile(file, "of one page"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor on_server,
                         BackingOpenat(DirFd::kCwd, file, O_RDONLY));
    ASSERT_THAT(BackingFsync(on_server), IsOk());
  }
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

  // A sync point after a COMMIT that failed once dcfs held no descriptor of the
  // file, whose row waits. The fsync of a new open says nothing if the client
  // has let go of the file (kernel_facts_nfs_test,
  // AnEvictedInodeTakesItsCommitErrorWithIt) or if somebody was told, as here,
  // where that is the program that writes: past dcfs, so that the COMMIT can be
  // made to fail that late. The sync point's syncfs hears of it.
  LOG(INFO) << "close of f, whose write was refused: " << fd.Close();
  ASSERT_OK_AND_ASSIGN(int failed_before, FailedRows());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor through,
      BackingOpenat(DirFd::kCwd, Outside(absl::StrCat(kMnt, "/late")), O_RDWR));
  EXPECT_THAT(through.Close(), IsOk());
  mount_->AwaitIdle();
  constexpr int kEvictingPasses = 3;  // As in kernel_facts_nfs_test.
  for (int pass = 0; pass < kEvictingPasses; ++pass) {
    ASSERT_THAT(DropKernelCaches(), IsOk());
  }
  mount_->AwaitNoLookups();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, Outside(absl::StrCat(kNfs, "/late")), O_RDWR));
  EXPECT_THAT(FailTheCommitUnder(server, late, writer, writer,
                                 [&] { return BackingFsync(writer); }),
              IsOkAndHolds(EIO));
  ASSERT_THAT(disk.Switch("linear", linear), IsOk());
  LOG(INFO) << "close of late: " << writer.Close();
  EXPECT_THAT(FailedRows(), IsOkAndHolds(failed_before));
  // Past the guest's vm.dirty_expire_centisecs, a day.
  constexpr absl::Duration kPastTheExpiry = absl::Hours(48);
  ASSERT_THAT(mount_->AdvanceClock(kPastTheExpiry), IsOk());
  mount_->AwaitIdle();
  EXPECT_THAT(FailedRows(), IsOkAndHolds(failed_before + 1));
}

}  // namespace
}  // namespace dcfs
