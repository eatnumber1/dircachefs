// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_PROMPT_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_PROMPT_H_

// What a run adds to the brief it was given before the worker reads it
// (foreman.py: CODER_CHECKLIST_INSTRUCTION, NON_INTERACTIVE_INSTRUCTION and
// COMPLETION_INSTRUCTION, and the commit instruction that keeps the
// message out of a file).

#include <string>
#include <string_view>

#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

// The worker's prompt: the brief, then what the run needs the turn to do. A
// write run (single, orchestrator) is told how to commit and to answer the
// coder's checklist; a read-only run is told that nobody answers questions.
// Every run is told to end with JOB-COMPLETE.
std::string WorkerPrompt(std::string_view brief, RunMode mode);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_PROMPT_H_
