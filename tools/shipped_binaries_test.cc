// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof, and none tried: it compares a file with the targets of the tree,
// which no proof has.
#include "tools/shipped_binaries.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

std::vector<std::string> SplitAtSpaces(std::string_view text) {
  return absl::StrSplit(text, ' ', absl::SkipWhitespace());
}

TEST(ShippedListTest, TheListOfShippedBinariesIsTheTrees) {
  std::vector<std::string> shipped;
  for (const std::string &path :
       SplitAtSpaces(RequiredVariable("BUILD_FILES"))) {
    ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(path));
    std::vector<std::string> of_file = ShippedBinaries(path, text);
    shipped.insert(shipped.end(), of_file.begin(), of_file.end());
  }
  EXPECT_THAT(ShippedListProblems(
                  SplitAtSpaces(RequiredVariable("SHIPPED_BINARIES")), shipped),
              IsEmpty());
}

TEST(ShippedBinariesTest, AreTheBinariesThatAreNotTestOnly) {
  constexpr std::string_view kBuild = R"(# cc_binary(
cc_binary(
    name = "one",
    srcs = ["one.cc"],
)

cc_binary(
    name = "test_only",
    testonly = 1,
    srcs = ["test_only.cc"],
)

cc_binary(
    name = "test_only_too",
    testonly = True,
)

cc_library(
    name = "library",
)
)";
  EXPECT_THAT(ShippedBinaries("BUILD.bazel", kBuild), ElementsAre("//:one"));
  EXPECT_THAT(ShippedBinaries("a/b/BUILD.bazel", kBuild),
              ElementsAre("//a/b:one"));
}

TEST(ShippedListProblemsTest, SayWhatIsMissingAndWhatIsGone) {
  std::vector<std::string> listed = {"//a:kept", "//a:gone"};
  std::vector<std::string> shipped = {"//a:kept", "//a:new"};
  EXPECT_THAT(ShippedListProblems(listed, shipped),
              ElementsAre(AllOf(StartsWith("//a:new: "), HasSubstr("fix: add")),
                          AllOf(StartsWith("//a:gone: "),
                                HasSubstr("fix: remove it"))));
}

}  // namespace
}  // namespace dcfs
