// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The external repositories linked into the shipped //dcfs:main are those of
// dcfs/shipped_deps.txt: a new one is a deliberate edit of that file.
#include <string>
#include <string_view>

#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/sbom/sbom.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::ElementsAreArray;
using ::testing::IsEmpty;
using ::testing::Not;

using Repositories = absl::btree_set<std::string>;

// The repositories that `graph`, the labels a binary depends on, links code
// of. Bazel's own, the platforms and the C++ rules configure the build and
// have none.
Repositories Linked(std::string_view graph) {
  Repositories linked = ExternalRepositories(graph);
  for (std::string_view build_only :
       {"bazel_tools", "platforms", "rules_cc+"}) {
    linked.erase(build_only);
  }
  return linked;
}

// The names in the list `text`.
Repositories Listed(std::string_view text) {
  Repositories listed;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line.substr(0, line.find('#')));
    if (!line.empty()) listed.emplace(line);
  }
  return listed;
}

TEST(ShippedDepsTest, TheBinaryLinksWhatTheListSays) {
  ASSERT_OK_AND_ASSIGN(std::string graph,
                       ReadFileToString(RequiredVariable("GRAPH")));
  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(RequiredVariable("SHIPPED_DEPS")));
  EXPECT_THAT(Listed(list), Not(IsEmpty()));
  EXPECT_THAT(Linked(graph), ElementsAreArray(Listed(list)))
      << "a new dependency in the shipped binary is a deliberate edit of "
         "dcfs/shipped_deps.txt";
}

TEST(ShippedDepsTest, ARepositoryThatOnlyConfiguresTheBuildIsNotLinked) {
  constexpr std::string_view kGraph =
      "@@//dcfs:main\n@@a+//x:y\n@@platforms//os:linux\n@@rules_cc+//x:y\n"
      "@@bazel_tools//tools/cpp:compiler\n";
  EXPECT_EQ(Linked(kGraph), Repositories({"a+"}));
  EXPECT_EQ(Linked(absl::StrCat(kGraph, "@@new+//x:y\n")),
            Repositories({"a+", "new+"}));
  EXPECT_EQ(Listed("# a comment\na+  # why\n\n"), Repositories({"a+"}));
}

}  // namespace
}  // namespace dcfs
