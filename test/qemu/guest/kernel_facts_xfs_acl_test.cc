// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// XFS keeps an ACL in an xattr of its own, which it shows beside the usual
// name (fs/xfs/xfs_acl.c, fs/xfs/xfs_xattr.c, Linux v6.18): what dcfs's
// BackingFilesystem::two_named_xattrs rests on (row F3223).
#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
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
constexpr std::string_view kDefault = "system.posix_acl_default";
constexpr std::string_view kSgiAccess = "trusted.SGI_ACL_FILE";
constexpr std::string_view kSgiDefault = "trusted.SGI_ACL_DEFAULT";
constexpr mode_t kOwnerAlone = 0700;
constexpr mode_t kNotTheAcls = 0711;  // SearchedBy: 0750

// The error of reading xattr `name` of `path`.
int ErrorOf(std::string_view path, std::string_view name) {
  return StatusToErrno(XattrOf(path, name).status());
}

class XfsAclFactsTest : public ::testing::Test {
 protected:
  void SetUp() override { ASSERT_THAT(Mkdir(dir_), IsOk()); }
  void TearDown() override {
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, dir_, AT_REMOVEDIR), IsOk());
  }

  std::string dir_ = absl::StrCat(TestTmp(), "/d");
};

TEST_F(XfsAclFactsTest, AnAclHasTwoNamesOfWhichRootAloneIsShownTheSecond) {
  ASSERT_THAT(BackingSetxattr(dir_, kAccess, SearchedBy(kAliceUid), 0), IsOk());
  EXPECT_THAT(XattrNamesOf(dir_),
              IsOkAndHolds(ElementsAre(kAccess, kSgiAccess)));
  ASSERT_THAT(BackingSetxattr(dir_, kDefault, SearchedBy(kAliceUid), 0),
              IsOk());
  EXPECT_THAT(
      XattrNamesOf(dir_),
      IsOkAndHolds(ElementsAre(kAccess, kDefault, kSgiDefault, kSgiAccess)));
  Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {}};
  EXPECT_THAT(InChild(
                  [&]() -> absl::StatusOr<std::string> {
                    ASSIGN_OR_RETURN(std::vector<std::string> names,
                                     XattrNamesOf(dir_));
                    return absl::StrJoin(names, " ");
                  },
                  alice),
              IsOkAndHolds(absl::StrCat(kAccess, " ", kDefault)));
}

TEST_F(XfsAclFactsTest, AChangeOfEitherNameOrOfTheModeChangesBothValues) {
  ASSERT_THAT(BackingSetxattr(dir_, kAccess, SearchedBy(kBobUid), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> bobs, XattrOf(dir_, kSgiAccess));
  ASSERT_THAT(BackingSetxattr(dir_, kAccess, SearchedBy(kAliceUid), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> alices, XattrOf(dir_, kSgiAccess));
  EXPECT_NE(alices, bobs);

  ASSERT_THAT(BackingSetxattr(dir_, kSgiAccess, bobs, 0), IsOk());
  EXPECT_THAT(XattrOf(dir_, kAccess), IsOkAndHolds(SearchedBy(kBobUid)));

  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, dir_, kOwnerAlone, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> after, XattrOf(dir_, kSgiAccess));
  EXPECT_NE(after, bobs);

  ASSERT_THAT(BackingRemovexattr(dir_, kSgiAccess), IsOk());
  EXPECT_THAT(XattrNamesOf(dir_), IsOkAndHolds(IsEmpty()));
}

// A write of the second name leaves the mode as it was, whatever it says.
TEST_F(XfsAclFactsTest, TheSecondNameLeavesTheMode) {
  ASSERT_THAT(BackingSetxattr(dir_, kAccess, SearchedBy(kAliceUid), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> sgi, XattrOf(dir_, kSgiAccess));
  ASSERT_THAT(BackingRemovexattr(dir_, kAccess), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, dir_, kNotTheAcls, 0), IsOk());
  ASSERT_THAT(BackingSetxattr(dir_, kSgiAccess, sgi, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, dir_, 0));
  EXPECT_EQ(st.st_mode, S_IFDIR | kNotTheAcls);
}

// One entry of a tag that there is not (xfs_acl_from_disk: EINVAL). A length
// that cannot be is EUCLEAN, and a trace in the kernel's log.
TEST_F(XfsAclFactsTest, AValueThatIsNoAclIsTakenAndListedButNotRead) {
  constexpr uint8_t kNoTag = 3;
  std::vector<uint8_t> no_acl = {0, 0, 0, 1, 0, 0, 0, kNoTag,
                                 0, 0, 0, 0, 0, 0, 0, 0};
  ASSERT_THAT(BackingSetxattr(dir_, kSgiAccess, no_acl, 0), IsOk());
  EXPECT_THAT(XattrNamesOf(dir_),
              IsOkAndHolds(ElementsAre(kAccess, kSgiAccess)));
  EXPECT_THAT(XattrOf(dir_, kSgiAccess), IsOkAndHolds(no_acl));
  EXPECT_EQ(ErrorOf(dir_, kAccess), EINVAL);
}

}  // namespace
}  // namespace dcfs
