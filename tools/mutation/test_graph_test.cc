// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_graph.h"

#include <optional>
#include <string_view>

#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"

namespace dcfs {
namespace {

std::optional<TestKind> KindOf(std::string_view test) {
  constexpr std::string_view kGraph = R"(digraph mygraph {
  "//t:unit" -> "//t:unit_bin"
  "//t:unit_bin" -> "//d:lib"
  "//t:guest" -> "//t:guest_image"
  "//t:guest_image" -> "//d:daemon_copy"
  "//d:daemon_copy" -> "//d:main"
  "//d:main" -> "//d:lib"
  "//t:both" -> "//t:unit_bin"
  "//t:both" -> "//d:main"
  "//t:none" -> "//t:other"
}
)";
  return KindOfTest(ParseLabelGraph(kGraph), test, "//d:lib", {"//d:main"});
}

TEST(KindOfTestTest, ABinaryThatLinksTheLibraryIsInside) {
  EXPECT_EQ(KindOf("//t:unit"), TestKind::kInside);
}

TEST(KindOfTestTest, ATestThatOnlyRunsTheDaemonIsOutside) {
  EXPECT_EQ(KindOf("//t:guest"), TestKind::kOutside);
}

TEST(KindOfTestTest, ATestThatDoesBothIsInside) {
  EXPECT_EQ(KindOf("//t:both"), TestKind::kInside);
}

TEST(KindOfTestTest, ALabelOnTwoPathsIsReadOnce) {
  LabelGraph graph = {{"//t:a", {"//t:b", "//t:c"}},
                      {"//t:b", {"//t:d"}},
                      {"//t:c", {"//t:d"}}};
  EXPECT_EQ(KindOfTest(graph, "//t:a", "//d:lib", {}), std::nullopt);
}

TEST(KindOfTestTest, ATestThatDoesNotReachTheLibraryHasNoKind) {
  EXPECT_EQ(KindOf("//t:none"), std::nullopt);
}

}  // namespace
}  // namespace dcfs
