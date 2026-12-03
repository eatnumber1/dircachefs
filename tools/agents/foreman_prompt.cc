// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_prompt.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

// A worker wrote its commit message to a file outside its lane, the write was
// refused and the run ended. The message goes inline, by heredoc.
constexpr std::string_view kCommitInstruction =
    "\n\nCommit with the message inline: run `git commit -F - <<'EOF'` with "
    "the message on the lines after it and a line `EOF` at the end; never "
    "write the message to a file, in the lane or outside it.";

// foreman.py CODER_CHECKLIST_INSTRUCTION (AGENTS.md, end-of-work checklists).
constexpr std::string_view kChecklistInstruction =
    "\n\nBefore your report, read docs/rules/checklist-coder.md in this "
    "checkout and answer each question for your diff and commits; fix every "
    "no, or say in the report why you did not.";

// foreman.py NON_INTERACTIVE_INSTRUCTION: a model that plans and asks for
// approval would otherwise end its turn with a question nobody reads.
constexpr std::string_view kNonInteractiveInstruction =
    "\n\nThis run is non-interactive: nobody will answer questions or approve "
    "plans. Do the task and give your full answer now.";

// foreman.py COMPLETION_INSTRUCTION: the line the owner looks for
// (TurnResult.job_complete).
constexpr std::string_view kCompletionInstruction =
    "\n\nWhen all work is finished and every background command has reported "
    "back, print the line JOB-COMPLETE as the last thing you say.";

}  // namespace

std::string WorkerPrompt(std::string_view brief, RunMode mode) {
  if (mode == RUN_MODE_READ_ONLY) {
    return absl::StrCat(brief, kNonInteractiveInstruction,
                        kCompletionInstruction);
  }
  return absl::StrCat(brief, kCommitInstruction, kChecklistInstruction,
                      kCompletionInstruction);
}

}  // namespace dcfs::foreman
