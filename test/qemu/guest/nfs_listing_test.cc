// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a cold listing of dcfs's over NFS asks the server for, by the client's
// own count of its requests (/proc/self/mountstats), and what it records. The
// server is the guest's knfsd, and the start is the library's, as the daemon
// refuses NFS as a source for now.
#include <fcntl.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/random/random.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/fd.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::Optional;

// How often the client has called `op` ("LOOKUP"), the guest's one NFS mount's.
absl::StatusOr<int64_t> Calls(std::string_view op) {
  ASSIGN_OR_RETURN(std::string stats,
                   ReadFileToString("/proc/self/mountstats"));
  int64_t calls = 0;
  std::string field = absl::StrCat(op, ":");
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    int64_t count = 0;
    if (words.size() > 1 && words[0] == field &&
        absl::SimpleAtoi(words[1], &count)) {
      calls += count;
    }
  }
  return calls;
}

class NfsListingTest : public Cthon04Test {};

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
      FileDescriptor root,
      BackingOpenat(DirFd::Cwd(), Outside(kNfs), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Connection db,
      sqlite3::ConnectionFactory{.path = "/cache/dcfs.db"}.Open());
  MountFds mounts;
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  ASSERT_OK_AND_ASSIGN(RootIdentity identity, ProbeRoot(ctx, root));
  ASSERT_THAT(Migrate(db, identity), IsOk());
  ASSERT_THAT(Startup(ctx, std::move(root), "boot", /*mount_id=*/1), IsOk());
  // The server moves the access times, by its own mount's flags.
  EXPECT_EQ(ctx.atime, AtimePolicy::kNever);
  EXPECT_THAT(ctx.derived_xattr_names, Contains("system.nfs4_acl"));
  ASSERT_OK_AND_ASSIGN(LookupResult dir,
                       LookupOrPopulate(ctx, kRootInode, "many"));

  ASSERT_OK_AND_ASSIGN(int64_t lookups, Calls("LOOKUP"));
  ASSERT_OK_AND_ASSIGN(int64_t opens, Calls("OPEN"));
  ASSERT_OK_AND_ASSIGN(int64_t opens_noattr, Calls("OPEN_NOATTR"));
  ASSERT_OK_AND_ASSIGN(int64_t lists, Calls("GETACL"));
  ASSERT_OK_AND_ASSIGN(int64_t xattrs, Calls("LISTXATTRS"));
  ASSERT_THAT(PopulateDirectory(ctx, dir.id).status(), IsOk());
  // chosen: a tenth of the files, where one for each would be one in ten times
  // as many; the client makes 1.
  constexpr int64_t kFewLookups = kFiles / 10;
  EXPECT_THAT(Calls("LOOKUP"), IsOkAndHolds(testing::Le(lookups + kFewLookups)))
      << "the attributes came with the names";
  EXPECT_THAT(Calls("OPEN"), IsOkAndHolds(opens));
  EXPECT_THAT(Calls("OPEN_NOATTR"), IsOkAndHolds(opens_noattr))
      << "for a generation that NFS does not have";
  EXPECT_THAT(Calls("GETACL"), IsOkAndHolds(lists));
  // The price of having them while the server's disk is up.
  EXPECT_THAT(Calls("LISTXATTRS"), IsOkAndHolds(xattrs + kFiles));

  // The names are all known, with no access list among them, which a chmod
  // would make another one.
  ASSERT_OK_AND_ASSIGN(LookupResult file,
                       LookupOrPopulate(ctx, dir.id, "file0000"));
  EXPECT_THAT(ListXattrs(ctx, file.id), IsOkAndHolds(Optional(IsEmpty())));
}

}  // namespace
}  // namespace dcfs
