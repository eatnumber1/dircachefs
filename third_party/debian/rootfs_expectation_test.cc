// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/rootfs_expectation.h"

#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/image_inodes.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Key;

// Of a program, and with the bit of set-user-ID.
constexpr mode_t kProgram = 0755;
constexpr mode_t kSetUidProgram = 04755;
constexpr std::string_view kContents = "five!";

TarEntry Entry(std::string name, TarKind kind, std::string target = "") {
  return {.name = std::move(name),
          .kind = kind,
          .mode = kProgram,
          .uid = 0,
          .gid = 0,
          .mtime = 0,
          .contents = kind == TarKind::kFile ? kContents : "",
          .target = std::move(target)};
}

TEST(ExpectedOfTest, FollowsTheLinksOfTheTar) {
  ASSERT_OK_AND_ASSIGN(RootfsExpectation expected,
                       ExpectedOf(std::vector<TarEntry>{
                           Entry("./", TarKind::kDirectory),
                           Entry("./usr/bin/", TarKind::kDirectory),
                           Entry("./bin", TarKind::kSymlink, "usr/bin"),
                           Entry("./abs", TarKind::kSymlink, "/usr/../bin"),
                           Entry("./bin/", TarKind::kDirectory),
                           Entry("./abs/perl", TarKind::kFile),
                           Entry("./perl5", TarKind::kHardLink, "./bin/perl"),
                           Entry("./perl6", TarKind::kHardLink, "perl5")}));
  EXPECT_THAT(expected.inodes,
              ElementsAre(Key(""), Key("abs"), Key("bin"), Key("perl5"),
                          Key("perl6"), Key("usr/bin"), Key("usr/bin/perl")));
  EXPECT_EQ(expected.inodes["bin"].type, "symlink");
  EXPECT_THAT(expected.hard_links,
              ElementsAre(ElementsAre("perl5", "perl6", "usr/bin/perl")));
}

TEST(ExpectedOfTest, WhatNoImageCanHoldIsAnError) {
  EXPECT_THAT(ExpectedOf(std::vector<TarEntry>{
                  Entry("a", TarKind::kHardLink, "missing")}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      ExpectedOf(std::vector<TarEntry>{Entry("a", TarKind::kSymlink, "a"),
                                       Entry("a/b", TarKind::kFile)}),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(DifferencesTest, NameThePathAndBothSides) {
  std::vector<TarEntry> entries = {Entry("usr", TarKind::kDirectory),
                                   Entry("usr/a", TarKind::kFile)};
  absl::btree_map<std::string, ImageInode> found;
  found["usr"] = {
      .type = "directory", .mode = kProgram, .size = 0, .target = ""};
  found["usr/a"] = {.type = "regular",
                    .mode = kProgram,
                    .size = kContents.size(),
                    .target = ""};
  auto differences = [&](const TarEntry &file) {
    absl::StatusOr<RootfsExpectation> expected =
        ExpectedOf(std::vector<TarEntry>{entries[0], file});
    if (expected.ok()) return Differences(*expected, found);
    return std::vector<std::string>{expected.status().ToString()};
  };
  EXPECT_THAT(differences(entries[1]), IsEmpty());

  TarEntry changed = entries[1];
  changed.mode = kSetUidProgram;
  EXPECT_THAT(differences(changed),
              ElementsAre("/usr/a: the tar has regular 4755 0:0 5, the image "
                          "regular 0755 0:0 5"));
  constexpr uid_t kUser = 1000;
  changed = entries[1];
  changed.uid = kUser;
  EXPECT_THAT(differences(changed),
              ElementsAre("/usr/a: the tar has regular 0755 1000:0 5, the "
                          "image regular 0755 0:0 5"));
  changed = entries[1];
  changed.contents = "";
  EXPECT_THAT(differences(changed),
              ElementsAre("/usr/a: the tar has regular 0755 0:0 0, the image "
                          "regular 0755 0:0 5"));
  changed = entries[1];
  changed.name = "usr/b";
  EXPECT_THAT(differences(changed), ElementsAre("/usr/b: not in the image"));
}

}  // namespace
}  // namespace dcfs
