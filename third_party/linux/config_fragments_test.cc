// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/config_fragments.h"

#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kConfig =
    "# Automatically generated\n"
    "CONFIG_A=y\n"
    "CONFIG_NAME=\"a=b\"\n"
    "# CONFIG_B is not set\n";

std::vector<std::string> Problems(const std::string &text) {
  return FragmentProblems(
      kConfig, std::vector<ConfigFragment>{{.name = "one", .text = text}});
}

TEST(FragmentProblemsTest, PassesWhatTheConfigHolds) {
  EXPECT_THAT(Problems("# A comment\n\nCONFIG_A=y\nCONFIG_NAME=\"a=b\"\n"
                       "# CONFIG_B is not set\n"),
              IsEmpty());
  EXPECT_THAT(Problems(""), IsEmpty());
}

TEST(FragmentProblemsTest, RefusesALineTheConfigLacks) {
  for (std::string line : {"CONFIG_A=m", "CONFIG_B=y", "CONFIG_C=y",
                           "# CONFIG_A is not set", "# CONFIG_C is not set"}) {
    EXPECT_THAT(Problems(line + "\n"),
                ElementsAre(StartsWith("one: \"" + line + "\" is not in")));
  }
}

TEST(FragmentProblemsTest, RefusesAMalformedLine) {
  for (std::string line : {"#CONFIG_B is not set", "#  CONFIG_B is not set",
                           "# CONFIG_B", "# CONFIG_B is not set "}) {
    EXPECT_THAT(
        Problems(line + "\n"),
        ElementsAre(AllOf(StartsWith("one: malformed"), HasSubstr(line))));
  }
  for (std::string line : {"A=y", "CONFIG_A", " CONFIG_A=y"}) {
    EXPECT_THAT(Problems(line + "\n"),
                ElementsAre("one: not an option line: " + line));
  }
}

TEST(FragmentProblemsTest, RefusesAFragmentWithNoFinalNewline) {
  EXPECT_THAT(Problems("CONFIG_A=y"),
              ElementsAre("one does not end in a newline"));
}

TEST(FragmentProblemsTest, RefusesAnOptionInTwoLines) {
  EXPECT_THAT(FragmentProblems(kConfig,
                               std::vector<ConfigFragment>{
                                   {.name = "one", .text = "CONFIG_A=y\n"},
                                   {.name = "two", .text = "CONFIG_A=y\n"}}),
              ElementsAre("CONFIG_A is set more than once: one two"));
}

}  // namespace
}  // namespace dcfs
