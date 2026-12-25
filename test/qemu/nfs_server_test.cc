// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest checks of the commands the cthon04 NFS cells start their server and
// client with (guest/nfs_server.h): StartNfsd passes rpc.nfsd guest/nfs.sh's
// grace, lease and thread count with only the cell's NFS version on and returns
// its failure, rpc.mountd gets the same version flags, and mount(8) the cell's
// version with locking on.
#include "test/qemu/guest/nfs_server.h"

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// StartNfsd with a stand-in for the command that reaches rpc.nfsd, so nothing
// starts a server: /bin/echo, which prints its arguments and exits
// 0, or /bin/false, which exits 1.
//
// Grace 10 s, lease 30 s and 8 threads are those of test/qemu/guest/nfs.sh
// (NFSD_TIMES and its thread count; its comment: the 90 s defaults of
// rpc.nfsd(8) made the first OPEN wait the whole grace period).
TEST(NfsdStartTest, NfsV4KeepsGraceLeaseAndThreads) {
  EXPECT_THAT(StartNfsd({"/bin/echo"}, NfsVersion::kV4),
              IsOkAndHolds("--grace-time 10 --lease-time 30 --no-nfs-version 3 "
                           "--nfs-version 4 8\n"));
}

// A test that must not see the lease run out (the spin-up ratchet over NFS)
// asks for the longest nfsd takes; the grace time stays 10 s.
TEST(NfsdStartTest, ALongerLeaseChangesOnlyTheLease) {
  EXPECT_THAT(StartNfsd({"/bin/echo"}, NfsVersion::kV4, 3600),
              IsOkAndHolds("--grace-time 10 --lease-time 3600 "
                           "--no-nfs-version 3 --nfs-version 4 8\n"));
}

TEST(NfsdStartTest, NfsV3KeepsGraceLeaseAndThreads) {
  EXPECT_THAT(StartNfsd({"/bin/echo"}, NfsVersion::kV3),
              IsOkAndHolds("--grace-time 10 --lease-time 30 --nfs-version 3 "
                           "--no-nfs-version 4 8\n"));
}

TEST(NfsdStartTest, BothVersionsTurnsNeitherOff) {
  EXPECT_THAT(StartNfsd({"/bin/echo"}, NfsVersion::kV3AndV4),
              IsOkAndHolds("--grace-time 10 --lease-time 30 --nfs-version 3 "
                           "--nfs-version 4 8\n"));
}

TEST(NfsdStartTest, ReturnsRpcNfsdsFailure) {
  EXPECT_THAT(
      StartNfsd({"/bin/false"}, NfsVersion::kV3),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("exited with status 1")));
}

TEST(RpcMountdArgsTest, GetsTheCellsVersionFlags) {
  EXPECT_THAT(RpcMountdArgs(NfsVersion::kV3),
              ElementsAre("--nfs-version", "3", "--no-nfs-version", "4",
                          "--foreground"));
  EXPECT_THAT(RpcMountdArgs(NfsVersion::kV4),
              ElementsAre("--no-nfs-version", "3", "--nfs-version", "4",
                          "--foreground"));
}

TEST(RpcMountdArgsTest, BothVersionsTurnsNeitherOff) {
  EXPECT_THAT(
      RpcMountdArgs(NfsVersion::kV3AndV4),
      ElementsAre("--nfs-version", "3", "--nfs-version", "4", "--foreground"));
}

TEST(NfsMountArgsTest, MountsTheCellsVersionWithLocking) {
  EXPECT_THAT(
      NfsMountArgs(NfsVersion::kV3, "127.0.0.1:/src", "/nfs"),
      ElementsAre("-t", "nfs", "-o", "vers=3", "127.0.0.1:/src", "/nfs"));
  EXPECT_THAT(
      NfsMountArgs(NfsVersion::kV4, "127.0.0.1:/mnt", "/nfs"),
      ElementsAre("-t", "nfs4", "-o", "vers=4.0", "127.0.0.1:/mnt", "/nfs"));
}

TEST(NfsMountArgsTest, MountsEachClientVersionWithItsOptions) {
  EXPECT_THAT(
      NfsMountArgs(NfsClientVersion::kV42, "127.0.0.1:/src", "/nfs"),
      ElementsAre("-t", "nfs4", "-o", "vers=4.2", "127.0.0.1:/src", "/nfs"));
  EXPECT_THAT(NfsMountArgs(NfsClientVersion::kV41, "127.0.0.1:/src", "/nfs",
                           "hard,nocto"),
              ElementsAre("-t", "nfs4", "-o", "vers=4.1,hard,nocto",
                          "127.0.0.1:/src", "/nfs"));
  EXPECT_THAT(
      NfsMountArgs(NfsClientVersion::kV40, "127.0.0.1:/src", "/nfs"),
      ElementsAre("-t", "nfs4", "-o", "vers=4.0", "127.0.0.1:/src", "/nfs"));
  EXPECT_THAT(
      NfsMountArgs(NfsClientVersion::kV3, "127.0.0.1:/src", "/nfs"),
      ElementsAre("-t", "nfs", "-o", "vers=3", "127.0.0.1:/src", "/nfs"));
}

}  // namespace
}  // namespace dcfs
