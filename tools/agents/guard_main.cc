// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The PreToolUse hook of Claude Code: reads its JSON on standard input and
// exits 2, with the reasons on standard error, for a command that a rule
// forbids (bash_guard.h). `tools/bazel run //tools/agents:install` puts it
// where .claude/settings.json starts it.
#include <unistd.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "groundrules/refusal.h"
#include "tools/agents/bash_guard.h"
#include "tools/agents/installed_guard.h"
#include "tools/agents/process_table.h"
#include "tools/mutation/json_text.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

constexpr int kRefused = 2;

absl::StatusOr<bool> HasChanges(const std::string &directory,
                                std::string_view path) {
  ASSIGN_OR_RETURN(std::string git, ResolveProgram("git", path));
  std::vector<std::string> argv = {
      "git",         "--no-optional-locks", "-C", directory, "status",
      "--porcelain", "--untracked-files=no"};
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(git, argv, Capture::kStdout));
  return run.wait_status == 0 && !run.output.empty();
}

// Whether the checkout at `directory` has changes to tracked files. False if
// git cannot tell: then it cannot reset them either.
bool IsDirty(const std::string &directory, std::string_view path) {
  absl::StatusOr<bool> has_changes = HasChanges(directory, path);
  LogIfFailed(has_changes, "whether the checkout has changes");
  return has_changes.ok() && *has_changes;
}

absl::StatusOr<GuardVerdict> JudgeStandardInput() {
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  // The hook's input may be a socket, which open(2) of /dev/stdin refuses.
  BorrowedFd standard_input(STDIN_FILENO);
  ASSIGN_OR_RETURN(std::string input, ReadAll(standard_input.get()));
  ProcessTable processes = ProcessTable::OfThisProcess();
  return JudgeHookInput(input, {.project = environment["CLAUDE_PROJECT_DIR"],
                                .home = environment["HOME"],
                                .processes = processes,
                                .is_dirty = [&](const std::string &directory) {
                                  return IsDirty(directory,
                                                 environment["PATH"]);
                                }});
}

// What the agent should know if the guard was built from other sources than its
// checkout has now, or empty. It goes on judging: a guard that refused would
// stop every agent of the machine at each change of a rule.
std::string StaleNote() {
  absl::StatusOr<std::string> program = syscalls::readlink("/proc/self/exe");
  absl::Status is_current =
      program.ok() ? CheckIsCurrent(*program) : program.status();
  if (is_current.ok()) return "";
  return absl::StrCat(
      "The installed bash_guard may lack a rule: ", is_current.ToString(),
      ". Run `tools/bazel run //tools/agents:install` in a checkout that is up "
      "to date with main.");
}

// Prints `context` for the agent, and no decision: the permission rules decide.
// https://code.claude.com/docs/en/hooks#pretooluse-decision-control
void PrintContext(std::string_view context) {
  JsonObject specific;
  specific.AddText("hookEventName", "PreToolUse");
  specific.AddText("additionalContext", context);
  JsonObject output;
  output.AddJson("hookSpecificOutput", specific.ToString());
  absl::PrintF("%s\n", output.ToString());
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, and Claude Code then
// blocks the command too (`onFailure` in .claude/settings.json).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::StatusOr<dcfs::GuardVerdict> verdict = dcfs::JudgeStandardInput();
  if (!verdict.ok()) {
    absl::FPrintF(stderr, "bash_guard: refused, since the guard failed: %s\n",
                  verdict.status().ToString());
    return dcfs::kRefused;
  }
  std::string stale = dcfs::StaleNote();
  if (verdict->refusals.empty()) {
    std::vector<std::string> notes = {verdict->context, stale};
    std::erase(notes, "");
    if (!notes.empty()) dcfs::PrintContext(absl::StrJoin(notes, "\n"));
    return 0;
  }
  for (const dcfs::Refusal &refusal : verdict->refusals) {
    absl::FPrintF(stderr, "bash_guard: refused: %s\n", refusal.text());
  }
  if (!stale.empty()) absl::FPrintF(stderr, "%s\n", stale);
  return dcfs::kRefused;
}
