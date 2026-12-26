// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/noisy_report.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "simdjson.h"

namespace dcfs {
namespace {

constexpr std::string_view kPassed = "PASSED";

// The length of the array `key` of `summary`, 0 if there is none.
size_t ArraySize(simdjson::dom::element summary, std::string_view key) {
  simdjson::dom::array array;
  if (summary.at_key(key).get(array) != simdjson::SUCCESS) return 0;
  return array.size();
}

NoisyTestSummary SummaryOf(simdjson::dom::element summary) {
  std::string_view status = "NO_STATUS";
  // Bazel leaves a field out where it has its default value; the variables
  // keep theirs then.
  if (summary.at_key("overallStatus").get(status) != simdjson::SUCCESS) {
    status = "NO_STATUS";
  }
  uint64_t runs = 0;
  if (summary.at_key("totalRunCount").get(runs) != simdjson::SUCCESS) runs = 0;
  uint64_t failed = ArraySize(summary, "failed");
  if (runs == 0) {
    runs = std::max<uint64_t>(failed + ArraySize(summary, "passed"), 1);
  }
  return {.status = std::string(status), .runs = runs, .failed_runs = failed};
}

// mkdir -p.
absl::Status MakeDirectories(std::string_view path) {
  size_t slash = 0;
  while (slash != std::string_view::npos) {
    slash = path.find('/', slash + 1);
    absl::Status made = MakeDirectory(path.substr(0, slash));
    if (!made.ok() && !absl::IsAlreadyExists(made)) return made;
  }
  return absl::OkStatus();
}

// What `path` is, through symlinks. None if that cannot be told, as for a link
// that dangles, loops or leads where this user may not look: standard error
// says why it is left out.
std::optional<mode_t> ModeOf(std::string_view path) {
  absl::StatusOr<struct stat> st = BackingFstatat(DirFd::kCwd, path);
  if (!st.ok()) {
    absl::FPrintF(stderr, "noisy_report: left out %s: %s\n", path,
                  st.status().ToString());
    return std::nullopt;
  }
  return st->st_mode;
}

absl::Status CopyTree(std::string_view from, std::string_view to) {
  // The directories still to copy, as paths below `from`.
  std::vector<std::string> directories = {""};
  while (!directories.empty()) {
    std::string directory = std::move(directories.back());
    directories.pop_back();
    RETURN_IF_ERROR(MakeDirectories(absl::StrCat(to, directory)));
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     ListDirectory(absl::StrCat(from, directory)));
    for (std::string_view name : names) {
      std::string below = absl::StrCat(directory, "/", name);
      std::string source = absl::StrCat(from, below);
      std::optional<mode_t> mode = ModeOf(source);
      if (!mode.has_value()) continue;
      if (S_ISDIR(*mode)) directories.push_back(below);
      if (!S_ISREG(*mode)) continue;
      ASSIGN_OR_RETURN(std::string contents, ReadFileToString(source));
      RETURN_IF_ERROR(WriteStringToFile(absl::StrCat(to, below), contents));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<NoisyTestSummaries> ParseNoisyTestSummaries(
    std::string_view events) {
  NoisyTestSummaries tests;
  simdjson::dom::parser parser;
  size_t number = 0;
  for (std::string_view line : absl::StrSplit(events, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty()) continue;
    simdjson::dom::element event;
    simdjson::error_code error =
        parser.parse(line.data(), line.size()).get(event);
    if (error != simdjson::SUCCESS || !event.is_object()) {
      return InvalidArgumentErrorBuilder()
             << "line " << number
             << " is not a JSON object: " << simdjson::error_message(error);
    }
    simdjson::dom::element summary;
    if (event.at_key("testSummary").get(summary) != simdjson::SUCCESS) {
      continue;
    }
    std::string_view label;
    if (event.at_pointer("/id/testSummary/label").get(label) !=
        simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "line " << number << " is a test summary with no label";
    }
    tests[label] = SummaryOf(summary);
  }
  return tests;
}

std::string NoisyReport(std::string_view name,
                        const NoisyTestSummaries &tests) {
  absl::btree_map<std::string_view, size_t> counts;
  std::string rows;
  for (const auto &[label, test] : tests) {
    ++counts[test.status];
    if (test.status == kPassed) continue;
    absl::StrAppend(&rows, "| `", label, "` | ",
                    absl::AsciiStrToLower(test.status), " | ", test.failed_runs,
                    " of ", test.runs, " |\n");
  }
  std::vector<std::string> outcomes;
  outcomes.reserve(counts.size());
  for (const auto &[status, count] : counts) {
    outcomes.push_back(absl::StrCat(count, " ", absl::AsciiStrToLower(status)));
  }
  std::string report = absl::StrCat(
      "### Noisy run: ", name, "\n\n", tests.size(),
      " tests: ", outcomes.empty() ? "none" : absl::StrJoin(outcomes, ", "),
      ".\n\n");
  if (rows.empty()) {
    absl::StrAppend(&report, "No failures and no flaky tests.\n");
    return report;
  }
  absl::StrAppend(
      &report, "| Test | Result | Failed runs |\n|---|---|---|\n", rows,
      "\nEach is a finding (a race or a kernel-timing dependence the quiet "
      "default hides), not a failed push: pin the interleaving in a "
      "deterministic test before fixing (AGENTS.md, \"Test first\"). Logs: "
      "the job's `noisy-report-*` artifact, under `logs/",
      name, "`.\n");
  return report;
}

absl::Status CopyNoisyLogs(const NoisyTestSummaries &tests,
                           std::string_view testlogs, std::string_view out) {
  RETURN_IF_ERROR(MakeDirectories(out));
  for (const auto &[label, test] : tests) {
    if (test.status == kPassed) continue;
    std::string below = absl::StrReplaceAll(label, {{"//", "/"}, {":", "/"}});
    std::string from = absl::StrCat(testlogs, below);
    std::optional<mode_t> mode = ModeOf(from);
    if (!mode.has_value() || !S_ISDIR(*mode)) continue;
    RETURN_IF_ERROR(CopyTree(from, absl::StrCat(out, below)));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
