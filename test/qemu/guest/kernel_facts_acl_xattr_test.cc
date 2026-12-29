// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts (U6, row F3263): ext4, xfs, btrfs and tmpfs all list no xattr
// for a mode-equivalent POSIX access ACL, and all four list an extended ACL as
// system.posix_acl_access (plus XFS's trusted.SGI_ACL_FILE) on setxattr and
// after chmod.
// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// filesystem ACL implementations (ext4, xfs, btrfs and tmpfs).
#include "test/qemu/guest/kernel_facts_acl_xattr.h"

#include <linux/magic.h>
#include <linux/posix_acl.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kAccess = "system.posix_acl_access";
constexpr std::string_view kSgiAccess = "trusted.SGI_ACL_FILE";
constexpr mode_t kAfterChmodMode = 0600;
constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
constexpr uint16_t kReadOnly = ACL_READ;

void ExpectExtendedAclListed(std::string_view path, bool is_xfs) {
  if (is_xfs) {
    EXPECT_THAT(XattrNamesOf(path),
                IsOkAndHolds(ElementsAre(kAccess, kSgiAccess)));
  } else {
    EXPECT_THAT(XattrNamesOf(path), IsOkAndHolds(ElementsAre(kAccess)));
  }
}

void CheckAclXattrsOn(std::string_view root) {
  ASSERT_OK_AND_ASSIGN(struct statfs stfs, syscalls::statfs(root));
  bool is_xfs = static_cast<uint64_t>(stfs.f_type) == XFS_SUPER_MAGIC;

  // A minimal (mode-equivalent) ACL lists no xattr.
  std::string minimal = absl::StrCat(root, "/minimal");
  ASSERT_THAT(WriteFile(minimal), IsOk());
  std::vector<uint8_t> mode_acl =
      PosixAcl({{.tag = ACL_USER_OBJ, .perm = kReadWrite},
                {.tag = ACL_GROUP_OBJ, .perm = kReadOnly},
                {.tag = ACL_OTHER, .perm = 0}});
  ASSERT_THAT(BackingSetxattr(minimal, kAccess, mode_acl, 0), IsOk());
  EXPECT_THAT(XattrNamesOf(minimal), IsOkAndHolds(IsEmpty()));

  // An extended ACL is listed as an xattr on setxattr (pinned for xfs by
  // XfsAclFactsTest) and stays listed after chmod.
  std::string extended = absl::StrCat(root, "/extended");
  ASSERT_THAT(WriteFile(extended), IsOk());
  ASSERT_THAT(BackingSetxattr(extended, kAccess, SearchedBy(kAliceUid), 0),
              IsOk());
  if (!is_xfs) {
    ExpectExtendedAclListed(extended, is_xfs);
  }

  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, extended, kAfterChmodMode, 0),
              IsOk());
  ExpectExtendedAclListed(extended, is_xfs);
}

TEST(AclXattrFactsTest, BackingFilesystem) { CheckAclXattrsOn(TestTmp()); }

}  // namespace

void RunAclXattrOnTmpfs() {
  std::string tmpfs = absl::StrCat(TestTmp(), "/tmpfs");
  ASSERT_THAT(Mkdir(tmpfs), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", tmpfs, "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup umount = [&tmpfs] {
    EXPECT_THAT(BackingUmount2(tmpfs, 0), IsOk());
  };
  CheckAclXattrsOn(tmpfs);
}

}  // namespace dcfs
