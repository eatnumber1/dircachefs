// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The prompt a worker of a run gets (foreman_prompt.h).
#include "tools/agents/foreman_prompt.h"

#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// A worker wrote its commit message to a file outside its lane, the call was
// refused and the run ended. The message goes inline, by heredoc.
TEST(WorkerPromptTest, AWriteWorkerCommitsWithTheMessageInlineByHeredoc) {
  for (RunMode mode : {RUN_MODE_SINGLE, RUN_MODE_ORCHESTRATOR}) {
    std::string prompt = WorkerPrompt("do the step", mode);
    EXPECT_THAT(prompt, StartsWith("do the step")) << mode;
    EXPECT_THAT(prompt, HasSubstr("git commit -F - <<'EOF'")) << mode;
    EXPECT_THAT(prompt, HasSubstr("never write the message to a file")) << mode;
  }
}

TEST(WorkerPromptTest, AWriteWorkerAnswersTheCodersChecklist) {
  EXPECT_THAT(WorkerPrompt("do the step", RUN_MODE_SINGLE),
              HasSubstr("docs/rules/checklist-coder.md"));
}

TEST(WorkerPromptTest, ARunEndsWithTheLineTheOwnerLooksFor) {
  for (RunMode mode :
       {RUN_MODE_SINGLE, RUN_MODE_ORCHESTRATOR, RUN_MODE_READ_ONLY}) {
    EXPECT_THAT(WorkerPrompt("do the step", mode),
                EndsWith("print the line JOB-COMPLETE as the last thing you "
                         "say."))
        << mode;
  }
}

TEST(WorkerPromptTest, AReadOnlyWorkerCommitsNothingAndIsToldNobodyAnswers) {
  std::string prompt = WorkerPrompt("survey it", RUN_MODE_READ_ONLY);
  EXPECT_THAT(prompt, StartsWith("survey it"));
  EXPECT_THAT(prompt, Not(HasSubstr("git commit")));
  EXPECT_THAT(prompt, Not(HasSubstr("checklist-coder")));
  EXPECT_THAT(prompt, HasSubstr("nobody will answer questions"));
}

}  // namespace
}  // namespace dcfs::foreman
