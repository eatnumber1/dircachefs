// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/statements.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::UnorderedElementsAreArray;

TEST(IsOneStatementTest, AcceptsOne) {
  for (std::string_view script : {
           " git add .",
           R"sh( echo "a=$(date +%s)" >>"$GITHUB_OUTPUT")sh",
           " |\n  a --b \\\n    --c\n\n",
           " >-\n  a\n  --b",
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
       }) {
    EXPECT_FALSE(IsOneStatement(script)) << script;
  }
}

// The steps that are still more are in shell_steps.txt, which only shrinks.
TEST(StepsOfSeveralStatementsTest, AreTheKnownOnes) {
  std::vector<std::string> found;
  for (std::string_view variable :
       {kCi, kRotation, kBackfill, std::string_view("PRESUBMIT_WORKFLOW")}) {
    for (const std::string &step : StepsOfSeveralStatements(
             RequiredVariable(variable), WorkflowOf(variable).steps)) {
      found.push_back(step);
    }
  }
  for (std::string_view variable :
       {"KEY_ACTION", "RESTORE_ACTION", "SAVE_ACTION"}) {
    for (const std::string &step : StepsOfSeveralStatements(
             RequiredVariable(variable), ParseActionSteps(FileOf(variable)))) {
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
