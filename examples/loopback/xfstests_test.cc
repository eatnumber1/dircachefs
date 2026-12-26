// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The generic tests of xfstests, run on the loopback file system: each does
// what xfstests.expected_failures and xfstests.not_run say of it, and passes
// if they say nothing.

#include "test/qemu/guest/xfstests.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/rootfs_image.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace loopback {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::ReadFileToString;
using ::dcfs::RunCommand;
using ::testing::IsEmpty;

constexpr int kShards = 8;

// The image of the suite, and in it the directories that are served.
constexpr char kImage[] = "/image";
constexpr std::string_view kSources = "/loopback";

std::string Data(std::string_view name) {
  return absl::StrCat("/test/data/", name);
}

std::string InImage(std::string_view path) {
  return absl::StrCat(kImage, path);
}

// An empty directory for the scratch file system. No mount of it is left.
absl::Status NewScratch() {
  std::string scratch = InImage(absl::StrCat(kSources, "/scratch"));
  dcfs::RemoveAll(scratch);
  return dcfs::Mkdir(scratch);
}

class LoopbackXfstestsTest : public testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    ASSERT_THAT(dcfs::MountRootfsImage(kImage), IsOk());
    ASSERT_THAT(RunCommand({"/bin/cp", Data("loopback"),
                            InImage("/sbin/mount.fuse.loopback")}),
                IsOk());
    // The served directories are on the test's own disk, not in the image.
    std::string sources = InImage(kSources);
    ASSERT_THAT(dcfs::Mkdir(sources), IsOk());
    ASSERT_THAT(RunCommand({"/bin/mount", "--bind",
                            std::string(dcfs::TestTmp()), sources}),
                IsOk());
    ASSERT_THAT(dcfs::Mkdir(absl::StrCat(sources, "/test")), IsOk());

    dcfs::XfstestsConfig config = {
        .type = "fuse.loopback",
        .test = {.source = "loopback_test", .directory = "/mnt/test"},
        .scratch = {.source = "loopback_scratch", .directory = "/mnt/scratch"}};
    suite_ = dcfs::XfstestsInImage(kImage, config);
    std::string local_config = dcfs::XfstestsLocalConfig(config);
    absl::StrAppend(
        &local_config, "export TEST_FS_MOUNT_OPTS='-o source=", kSources,
        "/test'\nexport MOUNT_OPTIONS='-o source=", kSources, "/scratch'\n");
    ASSERT_THAT(
        dcfs::WriteStringToFile(absl::StrCat(suite_.directory, "/local.config"),
                                local_config),
        IsOk());

    ASSERT_OK_AND_ASSIGN(group_list_,
                         ReadFileToString(absl::StrCat(
                             suite_.directory, "/tests/generic/group.list")));
    ASSERT_OK_AND_ASSIGN(lists_.expected_failures,
                         Entries("xfstests.expected_failures"));
    ASSERT_OK_AND_ASSIGN(lists_.not_run, Entries("xfstests.not_run"));
    ASSERT_OK_AND_ASSIGN(lists_.excluded, Entries("xfstests.excluded"));
  }

  static absl::StatusOr<std::vector<dcfs::XfstestsEntry>> Entries(
      std::string_view name) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(Data(name)));
    return dcfs::XfstestsEntries(text);
  }

  dcfs::XfstestsSuite suite_;
  dcfs::XfstestsLists lists_;
  std::string group_list_;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(LoopbackXfstestsTest, EachTestDoesWhatIsListed) {
  std::vector<std::string> selected =
      dcfs::XfstestsInGroup(group_list_, "auto", lists_.excluded);
  EXPECT_THAT(dcfs::XfstestsListProblems(group_list_, lists_, selected),
              IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> ids,
                       dcfs::XfstestsShard(selected, GetParam(), kShards));
  ASSERT_OK_AND_ASSIGN(std::vector<dcfs::XfstestsResult> results,
                       dcfs::RunXfstests(suite_, ids, NewScratch));
  // One line each: gtest shows only the first 32 entries of a container.
  EXPECT_EQ(absl::StrJoin(
                dcfs::XfstestsUnexpected(lists_, ids, results, "qemu"), "\n"),
            "");
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Shards, LoopbackXfstestsTest,
                         testing::Range(1, kShards + 1));

}  // namespace
}  // namespace loopback
