// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_graph.h"

#include <optional>
#include <string_view>

#include "bedrock/testonly/case_name.h"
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

class KindOfInsideTestTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(KindOfInsideTestTest, IsInside) {
  EXPECT_EQ(KindOf(GetParam().input), TestKind::kInside);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, KindOfInsideTestTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "ABinaryThatLinksTheLibraryIsInside",
                                 "//t:unit"},
                             bedrock::NamedInput<std::string_view>{
                                 "ATestThatDoesBothIsInside", "//t:both"}),
                         bedrock::CaseName());

TEST(KindOfTestTest, ATestThatOnlyRunsTheDaemonIsOutside) {
  EXPECT_EQ(KindOf("//t:guest"), TestKind::kOutside);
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
