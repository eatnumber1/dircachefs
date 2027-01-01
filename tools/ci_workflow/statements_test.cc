// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/statements.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAreArray;

TEST(IsOneStatementTest, AcceptsOne) {
  for (std::string_view script : {
           " git add .",
           R"sh( echo "a=$(date +%s)" >>"$GITHUB_OUTPUT")sh",
           " |\n  a --b \\\n    --c\n\n",
           " >-\n  a\n  --b",
           " >\n  a \\\n    --b\n\n",
           " a\n  --b",
           " (a)",
           " jq '.a | .b; .c'",
           R"sh( echo "a; b | c && it's")sh",
           R"sh( echo a\;b)sh",
           R"sh( echo "\";")sh",
           " a 2>&1",
           R"sh( test "${{ a && b || c }}" = x)sh",
           R"sh( echo "$(dirname "$A")" ${{ a | b }})sh",
       }) {
    EXPECT_TRUE(IsOneStatement(script)) << script;
  }
}

TEST(IsOneStatementTest, RefusesSeveral) {
  for (std::string_view script : {
           " |\n  a\n  b",
           " a; b",
           " a && b",
           " a || true",
           " a | b",
           " a & b",
           R"sh( echo "a=$(b | c)")sh",
           R"sh( echo "$(a)" | b)sh",
           " echo $(a) | b",
           " echo 'a' | b",
           " >\n  a &&\n  b",
           // YAML keeps the newline at an empty and a more indented line.
           " >\n  a\n\n  b",
           " >-\n  a\n    b\n  c",
           " a\n\n  b",
           R"sh( echo "`a; b`")sh",
           " echo `a`",
       }) {
    EXPECT_FALSE(IsOneStatement(script)) << script;
  }
}

TEST(StepsOfSeveralStatementsTest, AProgramBuiltAndThenRunIsNone) {
  constexpr std::string_view kBuild =
      "tools/bazel run --script_path=\"$RUNNER_TEMP/run.sh\" //a:b -- --c";
  auto steps_of = [kBuild](std::string_view last) {
    return StepsOfSeveralStatements(
        "f", {{.job = "j",
               .name = "s",
               .script = absl::StrCat(" |\n          ", kBuild, "\n          ",
                                      last, "\n")}});
  };
  EXPECT_THAT(steps_of("exec \"$RUNNER_TEMP/run.sh\""), IsEmpty());
  EXPECT_THAT(steps_of("\"$RUNNER_TEMP/run.sh\""), ElementsAre("f|j|s"));
}

// The steps that are still more are in shell_steps.txt, which only shrinks.
TEST(StepsOfSeveralStatementsTest, AreTheKnownOnes) {
  std::vector<std::string> found;
  for (std::string_view variable :
       {kCi, kRotation, kBackfill, kRedundantTests, kRun}) {
    for (const std::string &step : StepsOfSeveralStatements(
             RequiredVariable(variable), WorkflowOf(variable).steps)) {
      found.push_back(step);
    }
  }
  for (std::string_view variable :
       {"DROP_ACTION", "KEY_ACTION", "RESTORE_ACTION", "SAVE_ACTION"}) {
    for (const std::string &step : StepsOfSeveralStatements(
             RequiredVariable(variable), ParseActionSteps(FileOf(variable)))) {
      found.push_back(step);
    }
  }
  for (const BuildBuddyAction &action :
       ParseBuildBuddyActions(FileOf("BUILDBUDDY"))) {
    for (const std::string &step : StepsOfSeveralStatements(
             RequiredVariable("BUILDBUDDY"), action.steps)) {
      found.push_back(step);
    }
  }
  std::vector<std::string> known;
  for (std::string_view line :
       absl::StrSplit(FileOf("SHELL_STEPS"), '\n', absl::SkipEmpty())) {
    if (!line.starts_with('#')) known.emplace_back(line);
  }
  EXPECT_THAT(found, UnorderedElementsAreArray(known))
      << "fix: make the step one statement, or a program in C++ that it runs; "
         "a step that is one now leaves tools/ci_workflow/shell_steps.txt";
}

}  // namespace
}  // namespace dcfs
