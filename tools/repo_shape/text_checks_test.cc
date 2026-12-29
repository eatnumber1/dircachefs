// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/text_checks.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

// The problems of a tree that holds `binaries` and lists `rows`.
std::vector<std::string> BinaryProblems(absl::btree_set<std::string> binaries,
                                        std::string_view rows) {
  return TextsOfRealRules(ApprovedBinaries(SourceTree(
      {{"tools/approved_binaries.txt", absl::StrCat("# none\n", rows)}},
      std::move(binaries))));
}

TEST(ApprovedBinaries, RefusesOneThatIsNotListed) {
  EXPECT_THAT(BinaryProblems({"blob/x.bin"}, ""),
              ElementsAre(StartsWith("blob/x.bin: is a binary file")));
}

TEST(ApprovedBinaries, RefusesARowWithoutApproverOrReason) {
  for (std::string_view row : {"blob/x.bin", "blob/x.bin | | reason",
                               "blob/x.bin | russ", "blob/x.bin | russ | "}) {
    EXPECT_THAT(BinaryProblems({"blob/x.bin"}, row),
                ElementsAre(AllOf(StartsWith("blob/x.bin: "),
                                  HasSubstr("three non-empty fields"))))
        << row;
  }
}

TEST(ApprovedBinaries, RefusesARowForAFileThatIsNoBinary) {
  EXPECT_THAT(BinaryProblems({}, "gone.bin | russ | a fixture\n"),
              ElementsAre(StartsWith("gone.bin: is listed in")));
}

TEST(ApprovedBinaries, PassesOneThatIsListed) {
  EXPECT_THAT(BinaryProblems({"x.bin"}, "x.bin | russ | a fixture\n"),
              IsEmpty());
}

TEST(AgentsMdLinks, RefusesALinkToNoFile) {
  EXPECT_THAT(TextsOfRealRules(AgentsMdLinks(SourceTree(
                  {{"AGENTS.md",
                    "[a](docs/a.md#part) [b](/docs/a.md) [c](#part)\n"
                    "[d](https://example.com/) [e](docs/gone.md)\n"},
                   {"docs/a.md", ""}}))),
              ElementsAre(StartsWith(
                  "AGENTS.md:2: links docs/gone.md, which does not exist")));
}

}  // namespace
}  // namespace dcfs
