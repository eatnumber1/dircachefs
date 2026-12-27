// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the commit-msg hook asks of the presubmit's tools: a commit the
// presubmit would refuse for its `Weakens:` or `Grows:` lines is refused when
// it is made, with the tool's own report (docs/rules/process/test-weakening.md;
// russ, 2026-12-18: "Fix the weakens trailer so it's only needed on
// weakening tests"). tools/commit_subjects_main.cc runs it as
// `commit_subjects --commit-msg`; a CommandRunner runs git and the tools, so
// the unit tests script them.
#ifndef DCFS_TOOLS_COMMIT_SUBJECTS_HOOK_H_
#define DCFS_TOOLS_COMMIT_SUBJECTS_HOOK_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/command_runner.h"
#include "tools/refusal.h"

namespace dcfs {

// What the hook found.
struct CommitToolsVerdict {
  // The reports of the tools that refuse the commit, as they print them.
  std::string reports;
  std::vector<Refusal> refusals;
  // One line each: a tool that is missing, stale or could not judge. None
  // blocks the commit; the presubmit still decides.
  std::vector<std::string> warnings;
};

struct CommitToolsInput {
  // The message as it will be committed (template comments stripped).
  std::string message;
  // Where the installer put weakens_tool and grows_tool.
  std::string tools_directory;
  // The checkout, where the tools' sources are looked for.
  std::string workspace = ".";
};

// The directory GIT_COMMON_DIR/dcfs-hooks, where install_hooks puts the
// hook's binaries; empty when git cannot say.
std::string HookToolsDirectory(CommandRunner &runner);

// Runs weakens_tool and grows_tool over the commit that the index of the
// hook's own environment (GIT_INDEX_FILE) and `message` make, on top of HEAD.
// A refusal against HEAD is judged again on top of HEAD~1, since a
// `git commit --amend` replaces HEAD: only a tool that refuses both ways
// refuses. A merge commit and the first commit of a repository are not
// judged.
CommitToolsVerdict CheckCommitTools(CommandRunner &runner,
                                    const CommitToolsInput &input);

// The whole hook: `text` is `commit-msg<TAB>MESSAGE<NUL>` as the hook pipes
// it. The report for standard error, and the exit code: 0 or 1 (a refusal).
struct CommitHookResult {
  int exit_code = 0;
  std::string error_output;
};
CommitHookResult RunCommitMessageHook(CommandRunner &runner,
                                      std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_COMMIT_SUBJECTS_HOOK_H_
