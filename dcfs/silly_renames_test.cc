// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/silly_renames.h"

#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/mount_stats_text.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

TEST(SillyRenamesTest, ReadsTheCountOfTheNfsMount) {
  EXPECT_THAT(SillyRenamesIn(MountStatsText(5)), IsOkAndHolds(5u));
  EXPECT_THAT(SillyRenamesIn(MountStatsText(0, "nfs")), IsOkAndHolds(0u));
}

TEST(SillyRenamesTest, TakesNoOtherTextForACount) {
  EXPECT_THAT(SillyRenamesIn(""), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(SillyRenamesIn(MountStatsText(5, "ext4")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(SillyRenamesIn(MountStatsText(5, "nfs4", "2.0")),
              StatusIs(absl::StatusCode::kNotFound));
  for (std::string_view events : {"1 2 3", "",
                                  "1 2 3 4 5 6 7 8 9 10 11 12 13 "
                                  "14 15 16 17 18 19 20 21 x 23"}) {
    EXPECT_THAT(SillyRenamesIn(absl::StrCat(
                    "device s:/ mounted on /nfs with fstype nfs4 statvers=1.1\n"
                    "\tevents:\t",
                    events, "\n")),
                StatusIs(absl::StatusCode::kFailedPrecondition));
  }
}

// Each look is at the file as it is then, and tells of what is new since the
// one before. What cannot be read may hide one.
TEST(SillyRenamesTest, TellsOfEachChangeOnce) {
  std::string path = absl::StrCat(testing::TempDir(), "/mountstats");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, path, O_RDWR | O_CREAT, 0600));
  auto show = [&](const std::string &text) {
    ASSERT_THAT(BackingFtruncate(file, 0), absl_testing::IsOk());
    ASSERT_THAT(BackingPwrite(file, text.data(), text.size(), 0),
                IsOkAndHolds(text.size()));
  };
  show("");
  ASSERT_OK_AND_ASSIGN(FileDescriptor empty,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  EXPECT_THAT(SillyRenames::Make(std::move(empty)).status(),
              StatusIs(absl::StatusCode::kNotFound));

  show(MountStatsText(1));
  ASSERT_OK_AND_ASSIGN(FileDescriptor stats,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(SillyRenames renames,
                       SillyRenames::Make(std::move(stats)));
  EXPECT_FALSE(renames.MayHaveMadeOne());
  show(MountStatsText(2));
  EXPECT_TRUE(renames.MayHaveMadeOne());
  EXPECT_FALSE(renames.MayHaveMadeOne());
  show("");
  EXPECT_TRUE(renames.MayHaveMadeOne());
  show(MountStatsText(2));
  EXPECT_FALSE(renames.MayHaveMadeOne());
}

TEST(SillyRenamesTest, AFileThatCannotBeReadIsNoCount) {
  std::string path = absl::StrCat(testing::TempDir(), "/not_read");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor written,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT, 0600));
  EXPECT_FALSE(SillyRenames::Make(std::move(written)).ok());
}

}  // namespace
}  // namespace dcfs
