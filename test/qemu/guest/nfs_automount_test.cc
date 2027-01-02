// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs makes of a directory where the NFS client would mount another
// export of the server (IsAutomountPoint in dcfs/backing.cc): the listing that
// holds it works and has it as a boundary stub. The kernel WARNs at an open of
// one that is not O_PATH, and a WARN fails a guest
// (@bedrock//test/qemu:kernel_warning.h).
//
// The daemon refuses NFS as a source for now, so the start here is the
// library's, on the clones of the mount that a daemon makes.
#include <fcntl.h>

#include <string>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

class NfsAutomountTest : public DcfsCthon04Test {};

TEST_F(NfsAutomountTest, AnotherExportBelowSourceIsAStub) {
  ASSERT_THAT(EnterDebian(), IsOk());
  std::string disk = Outside(kSrc);
  ASSERT_THAT(Mkdir(absl::StrCat(disk, "/share")), IsOk());
  ASSERT_THAT(BackingMount("/dev/dcfs-scsi/sdb", absl::StrCat(disk, "/share"),
                           "ext4", 0, nullptr),
              IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(disk, "/share/inside")), IsOk());
  ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
  ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                        "rw,fsid=0,crossmnt,no_subtree_check,no_root_squash",
                        absl::StrCat("127.0.0.1:", kSrc)}),
              IsOk());
  ASSERT_THAT(
      InDebian(Command("/bin/mount", NfsMountArgs(NfsClientVersion::kV42,
                                                  "127.0.0.1:/", kNfs))),
      IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor opened,
      BackingOpenat(DirFd::kCwd, Outside(kNfs), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(SourceClones clones, CloneSourceToServe(opened));
  FileDescriptor root = std::move(clones.serving);
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Connection db,
      sqlite3::ConnectionFactory{.path = "/cache/dcfs.db"}.Open());
  MountFds mounts;
  mounts.SetNoAtime(std::move(clones.no_atime), std::move(clones.id_map));
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  OwnRequest request;
  ASSERT_OK_AND_ASSIGN(RootIdentity identity, ProbeRoot(ctx, request, root));
  ASSERT_THAT(Migrate(db, identity), IsOk());
  // A name for mountpoints=, as one that another filesystem is on.
  std::string names[] = {"share"};
  absl::StatusOr<MountpointsOnBacking> on_backing =
      CheckMountpointsOnBacking(ctx.filesystem, root, names);
  EXPECT_THAT(on_backing.status(), IsOk());
  if (on_backing.ok()) EXPECT_FALSE((*on_backing)["share"].has_value());
  ASSERT_THAT(Startup(ctx, request, std::move(root), "boot", /*mount_id=*/1),
              IsOk());

  // The name by itself, before anything listed its directory, and after.
  ASSERT_OK_AND_ASSIGN(LookupResult by_name,
                       LookupOrPopulate(ctx, request, kRootInode, "share"));
  EXPECT_EQ(by_name.kind, LookupResult::Kind::kRefused);
  EXPECT_THAT(PopulateDirectory(ctx, request, kRootInode).status(), IsOk());
  ASSERT_OK_AND_ASSIGN(LookupResult found,
                       LookupOrPopulate(ctx, request, kRootInode, "share"));
  EXPECT_EQ(found.id, by_name.id);
  EXPECT_EQ(found.kind, LookupResult::Kind::kRefused);
  EXPECT_TRUE(IsPlaceholderStub(found.id));
  EXPECT_THAT(GetSubvolume(ctx, found.id).status(), IsOk());
  // The directory beside it is as any other.
  ASSERT_OK_AND_ASSIGN(LookupResult beside,
                       LookupOrPopulate(ctx, request, kRootInode, "t"));
  EXPECT_EQ(beside.kind, LookupResult::Kind::kFound);
}

}  // namespace
}  // namespace dcfs
