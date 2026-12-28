// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The catalogue of the tree. A test apart from catalogue_test, as some of the
// tree's libraries are not in the coverage build, which measures that one.
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::FieldsAre;
using ::testing::HasSubstr;

// The names of the packages in `path`, a BUILD file, whose style_findings it
// names.
absl::StatusOr<absl::btree_set<std::string>> PackagesNamedIn(
    std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ScriptReadFile(path));
  static const absl::NoDestructor<RE2> kFindings(
      R"re("//([\w/]+):style_findings")re");
  absl::btree_set<std::string> packages;
  std::string_view rest = text;
  std::string package;
  while (RE2::FindAndConsume(&rest, *kFindings, &package)) {
    if (!package.starts_with("third_party/")) packages.insert(package);
  }
  return packages;
}

TEST(TreeCatalogueTest, HasEveryPackageThatTheStyleChecksRead) {
  ASSERT_OK_AND_ASSIGN(absl::btree_set<std::string> read,
                       PackagesNamedIn("tools/BUILD.bazel"));
  // The one that tools/BUILD.bazel names ":style_findings", and this one.
  read.insert("tools");
  EXPECT_EQ(read.erase("tools/helpers"), 1);
  EXPECT_THAT(PackagesNamedIn("tools/helpers/BUILD.bazel"), IsOkAndHolds(read));
}

// The catalogue of the tree, by the command that people call: it has what a
// package here, one of its tests' helpers and another module of ours declare.
TEST(TreeCatalogueTest, IsWhatHelpersSearches) {
  std::string helpers = ScriptPathFromEnv("HELPERS");
  EXPECT_THAT(RunScript(helpers, {"search", "ScriptNewDirectory"}),
              IsOkAndHolds(FieldsAre(0, HasSubstr("dcfs::ScriptNewDirectory  "
                                                  "tools/script_test.h:"))));
  EXPECT_THAT(
      RunScript(helpers, {"header", "bedrock/span_of.h"}),
      IsOkAndHolds(FieldsAre(0, HasSubstr("  @bedrock//bedrock:span_of\n"))));
}

}  // namespace
}  // namespace dcfs
