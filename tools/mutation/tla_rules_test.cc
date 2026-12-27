// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_rules.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::UnorderedElementsAre;

TEST(TlaRulesTest, MarkedLinesAreArid) {
  EXPECT_THAT(AridTlaLines("A == 1\n\\* mutation: arid begin a log\nB == 2\n"
                           "\\* mutation: arid end\n"
                           "C == 3 \\* mutation: arid a counter\n"),
              IsOkAndHolds(UnorderedElementsAre(2, 3, 4, 5)));
}

TEST(TlaRulesTest, ABadMarkIsAnError) {
  struct Case {
    std::string_view source;
    std::string_view error;
  };
  for (const Case &bad : std::vector<Case>{
           {.source = "\\* mutation: arid begin\n\\* mutation: arid end\n",
            .error = "line 1: `arid begin` needs a reason"},
           {.source = "\\* mutation: arid begin why\nA == 1\n",
            .error = "line 1: `arid begin` is never closed"},
           {.source = "\\* mutation: arid begin a\n\\* mutation: arid begin b",
            .error = "line 2: nested"},
           {.source = "A == 1\n\\* mutation: arid end\n",
            .error = "line 2: `arid end` without"},
           {.source = "A == x < y \\* mutation: arid\n",
            .error = "needs a reason"},
           {.source = "  \\* mutation: arid why\n",
            .error = "ends a line of code"}}) {
    EXPECT_THAT(
        AridTlaLines(bad.source),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(bad.error)));
  }
}

TEST(TlaRulesTest, ARuleMatchesDefinitionsByRegex) {
  ASSERT_OK_AND_ASSIGN(
      TlaAridRules arid,
      TlaAridRules::Parse("# c\n\ndef-regex ^Crash | views\n"));
  EXPECT_TRUE(arid.IsArid("CrashImage"));
  EXPECT_FALSE(arid.IsArid("NoCrash"));
}

TEST(TlaRulesTest, ABadRuleIsAnError) {
  for (std::string_view bad :
       {"def-regex ^Crash\n", "def-regex ^Crash | \n", "nonsense x | y\n",
        "def-regex a b | y\n", "def-regex ( | y\n"}) {
    EXPECT_THAT(TlaAridRules::Parse(bad),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("tla_arid.txt:1: ")))
        << bad;
  }
}

TEST(TlaRulesTest, TheRulesOfTheTreeAreRead) {
  ASSERT_OK_AND_ASSIGN(std::string rules,
                       ScriptReadFile(ScriptPathFromEnv("TLA_ARID")));
  EXPECT_THAT(TlaAridRules::Parse(rules), IsOk());
}

TEST(TlaRulesTest, ASetIsALine) {
  EXPECT_THAT(ParseTlaSets("# c\nregime: \"a\" \"b\"  # d\nx: p q r\n"),
              IsOkAndHolds(ElementsAre(ElementsAre("\"a\"", "\"b\""),
                                       ElementsAre("p", "q", "r"))));
  for (std::string_view bad : {"bad line\n", "x: one\n", ": a b\n"}) {
    EXPECT_THAT(ParseTlaSets(bad), StatusIs(absl::StatusCode::kInvalidArgument,
                                            HasSubstr("tla_sets.txt:1: ")))
        << bad;
  }
}

}  // namespace
}  // namespace dcfs
