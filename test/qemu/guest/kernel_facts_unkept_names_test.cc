// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The names in a case-insensitive (chattr +F) or encrypted (fscrypt) directory
// of an ext4 are not always the bytes that a listing gave, which is why dcfs
// serves neither (WhyNamesCannotBeKept in dcfs/backing.h). No dcfs is mounted.
#include <fcntl.h>
#include <linux/fscrypt.h>

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/unkept_names.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::Not;

absl::StatusOr<struct stat> StatOf(std::string_view path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

TEST(UnkeptNamesFactsTest, ACaseInsensitiveDirectoryHasNamesItDoesNotList) {
  std::string dir = absl::StrCat(TestTmp(), "/folded");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(FoldCase(dir), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(dir, "/Name"), "inside"), IsOk());
  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(ElementsAre("Name")));
  EXPECT_THAT(StatOf(absl::StrCat(dir, "/NAME")), IsOk());
}

// And no time of the directory tells.
TEST(UnkeptNamesFactsTest, TheNamesInAnEncryptedDirectoryChangeWithItsKey) {
  std::string dir = absl::StrCat(TestTmp(), "/encrypted");
  std::string name = absl::StrCat(dir, "/Name");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(Encrypt(dir), IsOk());
  ASSERT_THAT(WriteFile(name, "inside"), IsOk());
  ASSERT_THAT(ListDirectory(dir), IsOkAndHolds(ElementsAre("Name")));
  ASSERT_OK_AND_ASSIGN(struct stat before, StatOf(dir));

  ASSERT_OK_AND_ASSIGN(fscrypt_key_specifier key, AddKey(TestTmp()));
  ASSERT_THAT(RemoveKey(TestTmp(), key), IsOk());
  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(Not(ElementsAre("Name"))));
  EXPECT_EQ(StatusToErrno(StatOf(name).status()), ENOENT);
  ASSERT_OK_AND_ASSIGN(struct stat after, StatOf(dir));
  EXPECT_EQ(before.st_ctim.tv_sec, after.st_ctim.tv_sec);
  EXPECT_EQ(before.st_ctim.tv_nsec, after.st_ctim.tv_nsec);

  ASSERT_THAT(AddKey(TestTmp()), IsOk());
  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(ElementsAre("Name")));
}

}  // namespace
}  // namespace dcfs
