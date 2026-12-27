// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Refuses the shell commands that the rules forbid, before Claude Code runs
// them. A guard against known mistakes: a command that it cannot parse it
// allows. See README.md.
#ifndef DCFS_TOOLS_AGENTS_BASH_GUARD_H_
#define DCFS_TOOLS_AGENTS_BASH_GUARD_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "groundrules/refusal.h"
#include "tools/agents/process_table.h"

namespace dcfs {

// Where the guard judges a command.
struct GuardSetting {
  // The project directory of the session, or empty if it has none.
  std::string_view project;
  std::string_view home;
  const ProcessTable &processes;
  // Whether a directory's checkout has changes to tracked files.
  absl::FunctionRef<bool(const std::string &directory)> is_dirty;
};

struct GuardVerdict {
  std::vector<Refusal> refusals = {};
  // What the agent should know of a command that is allowed, or empty.
  std::string context = {};
};

// Judges `input`, the JSON that Claude Code gives a PreToolUse hook
// (https://code.claude.com/docs/en/hooks#pretooluse). One that is not as
// documented is refused: the guard cannot see what it would allow.
GuardVerdict JudgeHookInput(std::string_view input,
                            const GuardSetting &setting);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_BASH_GUARD_H_
