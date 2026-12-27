// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit-message check (tools/commit_subjects.h), from a checkout:

//   commit_subjects [--workspace=DIR] RANGE
//       (e.g. "$BEFORE..$GITHUB_SHA"; an empty or all-zero base checks the
//       tip only)
//   commit_subjects --stdin          (one subject per line; the self-check
//                                     //tools:commit_subjects_test uses it)
//   commit_subjects --stdin-log      (one `HASH<TAB>SUBJECT` per line, as
//                                     `git log --format='%h%x09%s'` prints)
//   commit_subjects --commit-msg     (the commit-msg hook: one message as
//                                     --stdin-messages, then the Weakens: and
//                                     Grows: checks of the commit it makes,
//                                     tools/commit_subjects_hook.h)
//   commit_subjects --stdin-messages (NUL-terminated messages, each
//                                     `HASH<TAB>SUBJECT`, a newline and the

//                                     body, as `git log -z --format=
//                                     '%h%x09%B'` prints)

// Merge commits of a RANGE are skipped. Exit status 1 names every offending
// commit by hash and subject, 2 is a usage error or a git that could not run.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "groundrules/refusal.h"
#include "tools/commit_subjects.h"
#include "tools/commit_subjects_hook.h"
#include "tools/process_runner.h"

namespace {

constexpr char kUsage[] =
    "usage: commit_subjects [--workspace=DIR] RANGE | --stdin | --stdin-log |"
    " --stdin-messages | --commit-msg\n";
// The arguments of a run (the program's own name counts): the range or the
// mode, and with `--workspace=DIR` before it.
constexpr size_t kWithRange = 2;
constexpr size_t kWithWorkspace = 3;
// A usage error, or a git that could not run: no verdict.
constexpr int kNoVerdict = 2;
// The id git writes for no commit (git-rev-parse(1): all zeros).
constexpr std::string_view kNoCommit =
    "0000000000000000000000000000000000000000..";

// The messages of RANGE (merge commits are skipped), as `git log -z` prints
// them.
absl::StatusOr<std::string> RangeMessages(std::string_view range,
                                          std::string_view path) {
  std::vector<std::string> argv = {"git", "log", "--no-merges", "-z",
                                   "--format=%h%x09%B"};
  if (absl::StartsWith(range, "..") || absl::StartsWith(range, kNoCommit)) {
    argv.emplace_back("-n");
    argv.emplace_back("1");
    argv.emplace_back(range.substr(range.find("..") + 2));
  } else {
    argv.emplace_back(range);
  }
  ASSIGN_OR_RETURN(std::string git, dcfs::ResolveProgram("git", path));
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(git, argv, dcfs::Capture::kStdout));
  if (run.wait_status != 0) {
    return absl::InternalError(absl::StrCat("git log ", range, " failed"));
  }
  return std::move(run.output);
}

absl::StatusOr<std::string> ReadStandardInput() {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor in,
                   dcfs::syscalls::open("/dev/stdin", 0));
  return dcfs::ReadAll(in);
}

// The standard input as one subject per line.
std::string WithNoHash(std::string_view text) {
  std::string out;
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  for (std::string_view line : lines) absl::StrAppend(&out, "-\t", line, "\n");
  return out;
}

absl::StatusOr<int> Run(std::string_view mode, std::string_view path) {
  std::vector<dcfs::CommitMessage> messages;
  bool trailers = true;
  if (mode == "--stdin" || mode == "--stdin-log") {
    ASSIGN_OR_RETURN(std::string text, ReadStandardInput());
    messages =
        dcfs::ParseCommitLog(mode == "--stdin" ? WithNoHash(text) : text);
    trailers = false;
  } else if (mode == "--stdin-messages" || mode == "--commit-msg") {
    ASSIGN_OR_RETURN(std::string text, ReadStandardInput());
    if (mode == "--commit-msg") {
      dcfs::ProcessRunner hook_runner{std::string(path)};
      dcfs::CommitHookResult hook =
          dcfs::RunCommitMessageHook(hook_runner, text);
      absl::FPrintF(stderr, "%s", hook.error_output);
      return hook.exit_code;
    }
    messages = dcfs::ParseCommitMessages(text);
  } else {
    ASSIGN_OR_RETURN(std::string text, RangeMessages(mode, path));
    messages = dcfs::ParseCommitMessages(text);
  }
  dcfs::ProcessRunner runner{std::string(path)};
  std::vector<dcfs::Refusal> problems =
      dcfs::CheckCommitMessages(messages, trailers, runner);
  absl::FPrintF(stderr, "%s", dcfs::Report(problems));
  return problems.empty() ? 0 : 1;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  // The tool's `--workspace=DIR` first (the history gate runs it from the
  // runfiles of Bazel's script, which is not the checkout).
  std::string_view workspace;
  if (args.size() == kWithWorkspace && args[1].starts_with("--workspace=")) {
    workspace = args[1].substr(sizeof("--workspace=") - 1);
    args.erase(args.begin() + 1);
  }
  if (args.size() != kWithRange) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kNoVerdict;
  }
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "commit_subjects: %s\n",
                  environment.status().ToString());
    return kNoVerdict;
  }
  // `bazel run` sets BUILD_WORKSPACE_DIRECTORY to the invoking checkout.
  if (workspace.empty()) {
    workspace = (*environment)["BUILD_WORKSPACE_DIRECTORY"];
  }
  if (!workspace.empty()) {
    if (absl::Status moved = dcfs::syscalls::chdir(workspace); !moved.ok()) {
      absl::FPrintF(stderr, "commit_subjects: %s\n", moved.ToString());
      return kNoVerdict;
    }
  }
  absl::StatusOr<int> status = Run(args[1], (*environment)["PATH"]);
  if (!status.ok()) {
    absl::FPrintF(stderr, "commit_subjects: %s\n", status.status().ToString());
    return kNoVerdict;
  }
  return *status;
}
