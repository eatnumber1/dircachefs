// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts (U7, row F3263): a frozen filesystem (FIFREEZE) still answers
// stat, readdir, lookup (present and absent) and open (read-only and
// write-only) without dcfs.
// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// filesystem freeze and VFS read paths (ext4, xfs and btrfs).
#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kContentA = "hello\n";
constexpr std::string_view kContentB = "world\n";

TEST(FrozenFactsTest, ReadOperationsAndOpenAnswerWhileFrozen) {
  std::string dir = absl::StrCat(TestTmp(), "/frozen_d");
  std::string file_a = absl::StrCat(dir, "/a");
  std::string file_b = absl::StrCat(dir, "/b");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(WriteFile(file_a, kContentA), IsOk());
  ASSERT_THAT(WriteFile(file_b, kContentB), IsOk());
  ASSERT_THAT(DropCaches(TestTmp()), IsOk());

  ASSERT_OK_AND_ASSIGN(FrozenFilesystem frozen,
                       FrozenFilesystem::Freeze(TestTmp()));

  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, file_a, 0));
  EXPECT_EQ(static_cast<size_t>(st.st_size), kContentA.size());

  EXPECT_THAT(ListDirectory(dir), IsOkAndHolds(UnorderedElementsAre("a", "b")));

  EXPECT_THAT(BackingFstatat(DirFd::kCwd, file_b, AT_SYMLINK_NOFOLLOW), IsOk());
  EXPECT_EQ(
      StatusToErrno(BackingFstatat(DirFd::kCwd, absl::StrCat(dir, "/missing"),
                                   AT_SYMLINK_NOFOLLOW)
                        .status()),
      ENOENT);

  ASSERT_OK_AND_ASSIGN(FileDescriptor ro,
                       BackingOpenat(DirFd::kCwd, file_a, O_RDONLY));
  EXPECT_THAT(ro.Close(), IsOk());
  EXPECT_THAT(ReadFileToString(file_a), IsOkAndHolds(kContentA));

  ASSERT_OK_AND_ASSIGN(FileDescriptor wo,
                       BackingOpenat(DirFd::kCwd, file_a, O_WRONLY | O_APPEND));
  EXPECT_THAT(wo.Close(), IsOk());

  ASSERT_THAT(frozen.Thaw(), IsOk());
}

}  // namespace
}  // namespace dcfs
