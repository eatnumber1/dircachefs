// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The diff-coverage check (diff_coverage.h) of the commits REV..HEAD:
//
//   bazel run //tools/diff_coverage:check -- --base=REV [--head=REV]
//       [--lcov=PATH] [--exemptions=PATH] [--workspace=DIR] [--prefix=P]...
//
// It writes nothing, so the tree it checks can be read-only. Exit status 0:
// nothing is uncovered. 1: something is. 2: there is no verdict, since an input
// cannot be read. Docs: tools/agents/README.md, "diff_coverage_check".
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "tools/diff_coverage/diff_coverage.h"
#include "tools/process_runner.h"
#include "tools/unchanged_lines.h"

namespace {

using Environment = absl::flat_hash_map<std::string, std::string>;

constexpr int kNoVerdict = 2;

struct Options {
  std::string base;
  std::string head = "HEAD";
  std::string lcov;
  std::string exemptions;
  std::string workspace;
  std::vector<std::string> prefixes;
};

absl::StatusOr<Options> ParseOptions(std::span<const std::string> arguments) {
  Options options;
  std::pair<std::string_view, std::string *> kinds[] = {
      {"--base", &options.base},
      {"--head", &options.head},
      {"--lcov", &options.lcov},
      {"--exemptions", &options.exemptions},
      {"--workspace", &options.workspace},
  };
  for (const std::string &argument : arguments) {
    std::pair<std::string, std::string> parts =
        absl::StrSplit(argument, absl::MaxSplits('=', 1));
    if (parts.first == "--prefix") {
      options.prefixes.push_back(parts.second);
      continue;
    }
    const auto *kind = absl::c_find_if(
        kinds, [&](const auto &option) { return option.first == parts.first; });
    if (kind == std::end(kinds)) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "no such option: " << argument;
    }
    *kind->second = parts.second;
  }
  if (options.base.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << "--base=REV is needed";
  }
  for (std::string_view revision : {options.base, options.head}) {
    if (revision.starts_with('-')) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "a revision cannot start with -: " << revision;
    }
  }
  if (options.prefixes.empty()) {
    options.prefixes = {"bedrock/", "dcfs/", "fusewire/", "bench/", "tools/"};
  }
  return options;
}

// The output of a program, which says itself what is wrong.
absl::StatusOr<std::string> Output(const std::string &program,
                                   std::span<const std::string> command) {
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(program, command, dcfs::Capture::kStdout));
  if (run.wait_status != 0) {
    return dcfs::InternalErrorBuilder() << program << " failed";
  }
  return std::move(run.output);
}

// The changed lines of the range, but those that change no behaviour.
absl::StatusOr<dcfs::ChangedLines> Changes(const Options &options,
                                           Environment &environment) {
  ASSIGN_OR_RETURN(std::string git,
                   dcfs::ResolveProgram("git", environment["PATH"]));
  // The algorithm is named: a user's diff.algorithm must not change which lines
  // are judged.
  std::string diff_command[] = {"git",
                                "-C",
                                options.workspace,
                                "-c",
                                "core.quotepath=off",
                                "diff",
                                "--diff-algorithm=myers",
                                "-U0",
                                "--no-color",
                                "--no-ext-diff",
                                options.base,
                                options.head,
                                "--"};
  ASSIGN_OR_RETURN(std::string diff, Output(git, diff_command));
  ASSIGN_OR_RETURN(dcfs::ChangedLines changed, dcfs::ParseChangedLines(diff));
  const std::string &tool = environment["UNCHANGED_LINES"];
  std::string tool_command[] = {tool,
                                absl::StrCat("--workspace=", options.workspace),
                                absl::StrCat("--base=", options.base),
                                absl::StrCat("--head=", options.head)};
  ASSIGN_OR_RETURN(std::string rows, Output(tool, tool_command));
  for (const auto &[file, lines] : dcfs::ParseUnchangedRows(rows)) {
    std::erase_if(changed[file], [&](const dcfs::ChangedLine &line) {
      return absl::c_linear_search(lines.unchanged, line.number);
    });
    if (changed[file].empty()) changed.erase(file);
  }
  return changed;
}

absl::StatusOr<dcfs::DiffCoverageVerdict> Check(
    std::span<const std::string> arguments) {
  ASSIGN_OR_RETURN(Options options, ParseOptions(arguments));
  ASSIGN_OR_RETURN(Environment environment, dcfs::ReadEnvironment());
  if (options.workspace.empty()) {
    options.workspace = environment["BUILD_WORKSPACE_DIRECTORY"];
  }
  if (options.workspace.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "no workspace: run it with `bazel run`, which sets "
              "BUILD_WORKSPACE_DIRECTORY, or give --workspace=DIR";
  }
  if (options.lcov.empty()) {
    // The report of the last `bazel coverage` run, whose output base
    // tools/agents/bazel_gate.py links to. One in bazel-out is an old one.
    options.lcov =
        absl::StrCat(options.workspace,
                     "/bazel-coverage-out/_coverage/_coverage_report.dat");
  } else if (!options.lcov.starts_with('/')) {
    options.lcov =
        absl::StrCat(environment["BUILD_WORKING_DIRECTORY"], "/", options.lcov);
  }
  if (options.exemptions.empty()) {
    options.exemptions = absl::StrCat(options.workspace, "/docs/coverage.md");
  }
  ASSIGN_OR_RETURN(dcfs::ChangedLines changed, Changes(options, environment));
  absl::StatusOr<std::string> lcov = dcfs::ReadFileToString(options.lcov);
  if (!lcov.ok()) {
    return dcfs::NotFoundErrorBuilder()
           << "no coverage report at " << options.lcov << " (" << lcov.status()
           << "): run `bazel coverage` first, or give --lcov=PATH";
  }
  ASSIGN_OR_RETURN(dcfs::CoverageReport report,
                   dcfs::ParseCoverageReport(*lcov));
  ASSIGN_OR_RETURN(std::string document,
                   dcfs::ReadFileToString(options.exemptions));
  absl::StatusOr<std::vector<dcfs::Exemption>> exemptions =
      dcfs::ParseExemptions(document);
  if (!exemptions.ok()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << options.exemptions << ": " << exemptions.status();
  }
  return dcfs::JudgeDiffCoverage(changed, report, *exemptions,
                                 options.prefixes);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  std::vector<std::string> arguments(argv_span.begin(), argv_span.end());
  absl::StatusOr<dcfs::DiffCoverageVerdict> verdict = Check(arguments);
  if (!verdict.ok()) {
    absl::PrintF("diff_coverage: %s\n", verdict.status().ToString());
    return kNoVerdict;
  }
  absl::PrintF("%s", verdict->report);
  return verdict->passed ? 0 : 1;
}
