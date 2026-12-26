// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lines of a range that change no behaviour (tools/unchanged_lines.h), for
// the history gate and the diff-coverage check:

//   unchanged_lines [--workspace=DIR] --base=REV --head=REV

// It prints the rows of FormatUnchangedRows: `file ADDED NAME` for each file
// the range changes with lines, and `unchanged LINE NAME` for each of its
// lines that change no behaviour or hold no code. The diff is the one CI makes
// (`git diff -U0`, Git's myers algorithm), and a namespace is retired when no
// file of HEAD declares it. Exit status 2 is a usage error or a git that
// failed.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/base/environment.h"
#include "tools/process_runner.h"
#include "tools/unchanged_lines.h"

namespace {

constexpr int kNoVerdict = 2;
// wait(2): a child that exited with status 1 (git grep: no match).
constexpr int kExitedWithOne = 1 << 8;
constexpr char kUsage[] =
    "usage: unchanged_lines [--workspace=DIR] --base=REV --head=REV\n";

// Runs `git args`; its output, or "" for the no match (exit 1) of a `grep`.
absl::StatusOr<std::string> Git(std::string_view path,
                                std::vector<std::string> args) {
  ASSIGN_OR_RETURN(std::string git, dcfs::ResolveProgram("git", path));
  args.insert(args.begin(), "git");
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(git, args, dcfs::Capture::kStdout));
  bool grep = absl::c_linear_search(args, "grep");
  if (run.wait_status == 0 || (grep && run.wait_status == kExitedWithOne)) {
    return std::move(run.output);
  }
  return absl::InternalError(absl::StrCat("git ", args[1], " failed"));
}

// The namespaces of `candidates` that no file of `head` declares.
absl::StatusOr<std::vector<std::string>> Retired(
    std::string_view path, std::string_view head,
    std::vector<std::string> candidates) {
  std::vector<std::string> retired;
  for (std::string &name : candidates) {
    ASSIGN_OR_RETURN(
        std::string found,
        Git(path, {"grep", "-l", "-E",
                   absl::StrCat("^[[:space:]]*(inline[[:space:]]+)?namespace"
                                "[[:space:]]+([[:alnum:]_]+::)*",
                                name, "([[:space:]]|[{]|::|$)"),
                   std::string(head), "--"}));
    if (found.empty()) retired.push_back(std::move(name));
  }
  return retired;
}

// The files of `head` (a revision) that hold a raw string, each with the line
// of its first one.
absl::StatusOr<absl::btree_map<std::string, int>> RawStringFiles(
    std::string_view path, std::string_view head) {
  ASSIGN_OR_RETURN(std::string found,
                   Git(path, {"grep", "-n", "-z", "-F", "-e", "R\"",
                              std::string(head), "--"}));
  absl::btree_map<std::string, int> files;
  std::string prefix = absl::StrCat(head, ":");
  for (std::string_view match :
       absl::StrSplit(found, '\n', absl::SkipEmpty())) {
    // NAME, a NUL, the line's number, a NUL, the line. A match in a binary
    // file is a sentence with no number.
    std::vector<std::string_view> parts =
        absl::StrSplit(match, absl::MaxSplits('\0', 2));
    std::string_view name = parts[0];
    absl::ConsumePrefix(&name, prefix);
    int line = 0;
    if (parts.size() > 1) std::ignore = absl::SimpleAtoi(parts[1], &line);
    // The matches of a file come in the order of its lines.
    files.emplace(name, line);
  }
  return files;
}

absl::StatusOr<std::string> Rows(std::string_view path, std::string_view base,
                                 std::string_view head) {
  ASSIGN_OR_RETURN(
      std::string diff,
      Git(path, {"-c", "core.quotepath=off", "diff", "--diff-algorithm=myers",
                 "-U0", "--no-color", "--no-ext-diff", std::string(base),
                 std::string(head), "--"}));
  ASSIGN_OR_RETURN(std::vector<std::string> retired,
                   Retired(path, head, dcfs::RemovedNamespaces(diff)));
  using RawStrings = absl::btree_map<std::string, int>;
  ASSIGN_OR_RETURN(RawStrings raw, RawStringFiles(path, head));
  ASSIGN_OR_RETURN(RawStrings before, RawStringFiles(path, base));
  for (const auto &[name, line] : before) {
    raw.emplace(name, dcfs::kNoRawStringAtHead);
  }
  return dcfs::FormatUnchangedRows(dcfs::AddedLinesOf(diff, retired, raw));
}

// The value of `--NAME=VALUE`, if `argument` is it.
bool Option(std::string_view argument, std::string_view name,
            std::string *value) {
  if (!absl::ConsumePrefix(&argument, absl::StrCat("--", name, "="))) {
    return false;
  }
  *value = argument;
  return true;
}

// The whole command: what it prints is the rows, and a failure is its status.
absl::Status Run(const std::vector<std::string> &arguments) {
  std::string workspace;
  std::string base;
  std::string head;
  for (const std::string &argument : arguments) {
    if (!Option(argument, "workspace", &workspace) &&
        !Option(argument, "base", &base) && !Option(argument, "head", &head)) {
      return absl::InvalidArgumentError(kUsage);
    }
  }
  // A revision that starts with `-` would be an option of git.
  if (base.empty() || head.empty() || base[0] == '-' || head[0] == '-') {
    return absl::InvalidArgumentError(kUsage);
  }
  ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());
  if (!workspace.empty()) RETURN_IF_ERROR(dcfs::syscalls::chdir(workspace));
  ASSIGN_OR_RETURN(std::string rows, Rows(environment["PATH"], base, head));
  absl::FPrintF(stdout, "%s", rows);
  return absl::OkStatus();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  absl::Status done =
      Run(std::vector<std::string>(args.begin() + 1, args.end()));
  if (done.ok()) return 0;
  absl::FPrintF(stderr, "unchanged_lines: %s\n", done.ToString());
  return kNoVerdict;
}
