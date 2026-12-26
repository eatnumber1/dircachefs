// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/workflow_edits.h"

#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// An edit that changes nothing would let the test that makes it pass for
// another reason than the one it names.
TEST(WorkflowEditsTest, AnEditOfWhatIsNotThereFailsTheTest) {
  EXPECT_NONFATAL_FAILURE(
      EXPECT_EQ(Edited("a", {.old_text = "b", .new_text = "c"}), "a"),
      "not in the text: b");
  EXPECT_NONFATAL_FAILURE(
      EXPECT_EQ(EditedFrom("a", "x", {.old_text = "a", .new_text = "c"}), "a"),
      "not in the text: a");
  EXPECT_NONFATAL_FAILURE(EXPECT_EQ(StepText("a", "One"), ""), "no step One");
}

TEST(WorkflowEditsTest, AFileThatCannotBeReadFailsTheTest) {
  EXPECT_NONFATAL_FAILURE(EXPECT_EQ(FileOf("HOME"), ""), "HOME: ");
}

}  // namespace
}  // namespace dcfs
