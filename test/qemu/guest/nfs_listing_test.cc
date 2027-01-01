// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a cold listing of dcfs's over NFS asks the server for, by the client's
// own count of its requests (/proc/self/mountstats), and what it records. The
// server is the guest's knfsd, and the start is the library's, as the daemon
// refuses NFS as a source for now.
#include <fcntl.h>

#include <cstdint>
#include <string>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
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
#include "dcfs/testonly/list_and_probe.h"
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
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::Optional;

class NfsListingTest : public DcfsCthon04Test {};

TEST_F(NfsListingTest, AColdListingAsksForNothingInVain) {
  constexpr int64_t kFiles = 2000;
  ASSERT_THAT(EnterDebian(), IsOk());
  std::string many = absl::StrCat(Outside(kSrc), "/many");
  ASSERT_THAT(Mkdir(many), IsOk());
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrFormat("%s/file%04d", many, i)), IsOk());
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
  ASSERT_THAT(Startup(ctx, request, std::move(root), "boot", /*mount_id=*/1),
              IsOk());
  // The server moves the access times, by its own mount's flags.
  EXPECT_EQ(ctx.atime, AtimePolicy::kNever);
  EXPECT_THAT(ctx.derived_xattr_names, Contains("system.nfs4_acl"));
  ASSERT_OK_AND_ASSIGN(LookupResult dir,
                       LookupOrPopulate(ctx, request, kRootInode, "many"));

  ASSERT_OK_AND_ASSIGN(int64_t lookups, NfsClientCalls("LOOKUP"));
  ASSERT_OK_AND_ASSIGN(int64_t opens, NfsClientCalls("OPEN"));
  ASSERT_OK_AND_ASSIGN(int64_t opens_noattr, NfsClientCalls("OPEN_NOATTR"));
  ASSERT_OK_AND_ASSIGN(int64_t lists, NfsClientCalls("GETACL"));
  ASSERT_OK_AND_ASSIGN(int64_t xattrs, NfsClientCalls("LISTXATTRS"));
  ASSERT_THAT(ListAndProbe(ctx, dir.id), IsOk());
  // chosen: a tenth of the files, where one for each would be one in ten times
  // as many; the client makes 1.
  constexpr int64_t kFewLookups = kFiles / 10;
  EXPECT_THAT(NfsClientCalls("LOOKUP"),
              IsOkAndHolds(testing::Le(lookups + kFewLookups)))
      << "the attributes came with the names";
  EXPECT_THAT(NfsClientCalls("OPEN"), IsOkAndHolds(opens));
  EXPECT_THAT(NfsClientCalls("OPEN_NOATTR"), IsOkAndHolds(opens_noattr))
      << "for a generation that NFS does not have";
  EXPECT_THAT(NfsClientCalls("GETACL"), IsOkAndHolds(lists))
      << "a file's is read when the kernel asks";
  // The price of having them while the server's disk is up.
  EXPECT_THAT(NfsClientCalls("LISTXATTRS"), IsOkAndHolds(xattrs + kFiles));

  // The names are all known, with no ACL among them, which a chmod
  // would make another one.
  ASSERT_OK_AND_ASSIGN(LookupResult file,
                       LookupOrPopulate(ctx, request, dir.id, "file0000"));
  EXPECT_THAT(ListXattrs(ctx, file.id), IsOkAndHolds(Optional(IsEmpty())));
}

}  // namespace
}  // namespace dcfs
