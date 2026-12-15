// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/noisy_verdicts.h"

#include <cstddef>
#include <iterator>
#include <map>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"

namespace dcfs::noisy_verdicts {
namespace {

// At most this many differing lines are printed per run.
constexpr size_t kLinesPerRun = 5;
// A target needs this many runs to be compared with itself.
constexpr size_t kLeastRuns = 2;

// What counts as a verdict (the TEST/xfstests/gtest/TAP lines of the guest
// tests, trace_validate.sh's summary, run-qemu.sh's result and kill lines,
// ALL-TESTS-PASSED and the expected-oops line).
const std::regex &Verdict() {
  static const std::regex kVerdict(
      R"(^(TEST \S+ (PASS|FAIL|SKIP|DISABLED)|xfstests: \S+ (pass|fail|notrun)|)"
      R"(\[ +(OK|FAILED|SKIPPED) +\] |ok \d+|not ok \d+|PASS:|FAIL:|)"
      R"(trace_validate\.sh: (\d+ valid|PASS|FAIL|rejected:)|)"
      R"(== RESULT: (PASS|FAIL|HANG-SUSPECTED)|run-qemu\.sh: QEMU killed at ')"
      R"(|ALL-TESTS-PASSED$|run-qemu\.sh: the guest's kernel oops is expected))");
  return kVerdict;
}

const std::regex &Colour() {
  static const std::regex kColour("\x1b\\[[0-9;]*m");
  return kColour;
}

// What differs between runs of a correct test, each replaced by `<t>`.
const std::regex &Varying() {
  static const std::regex kVarying(
      R"(\b\d+(\.\d+)?\s*(ms|us|s|sec|seconds|minutes)\b|dcfs-cpu=\S+|)"
      R"(\((\d+ ms)\)|\b(reads|writes|sectors_read|sectors_written|flushes)=\d+|)"
      R"( TLC \d+(min \d+)?s|\(see [^)]*\)|host CPU pressure [^;)]*|)"
      R"(IO pressure [^;)]*)");
  return kVarying;
}

constexpr std::string_view kLoadStarved = " [load-starved]";

std::string Without(std::string line, std::string_view text) {
  for (size_t at = line.find(text); at != std::string::npos;
       at = line.find(text, at)) {
    line.erase(at, text.size());
  }
  return line;
}

struct Run {
  std::string name;  // `run_N_of_M`
  std::string log;   // the path of its `test.log`
};

// How Bazel names the directory of a run of a test: `run_N_of_M`
// (`--runs_per_test`), preceded by `shard_K_of_S_` for a sharded test. Sets
// `shard` (empty if unsharded) and `run`, and says whether `name` is one.
bool ParseRunDirectory(const std::string &name, std::string *shard,
                       std::string *run) {
  static const std::regex kRunDirectory(
      "(shard_[0-9]+_of_[0-9]+)?_?(run_[0-9]+_of_[0-9]+)");
  std::smatch match;
  if (!std::regex_match(name, match, kRunDirectory)) return false;
  *shard = match[1].str();
  *run = match[2].str();
  return true;
}

absl::StatusOr<std::vector<std::string>> LinesOf(const std::string &log) {
  absl::StatusOr<std::string> text = testonly::ReadFileToString(log);
  if (!text.ok()) return text.status();
  return VerdictLines(*text);
}

// The lines of `lines` that `common` does not account for (a multiset
// difference of two sorted vectors).
std::vector<std::string> Beyond(const std::vector<std::string> &lines,
                                const std::vector<std::string> &common) {
  std::vector<std::string> out;
  absl::c_set_difference(lines, common, std::back_inserter(out));
  return out;
}

// `//package:target` of the directory `target`, relative to `root`, and
// ` (shard_K_of_S)` if `shard` is not empty.
std::string Describe(std::string_view root, std::string_view target,
                     const std::string &shard) {
  target.remove_prefix(root.size() + 1);
  size_t slash = target.rfind('/');
  std::string_view package =
      slash == std::string_view::npos ? "" : target.substr(0, slash);
  return absl::StrCat("//", package, ":", target.substr(slash + 1),
                      shard.empty() ? "" : absl::StrCat(" (", shard, ")"));
}

// The problem of the runs of one target (or shard), or "" if they agree.
absl::StatusOr<std::string> Disagreement(const std::vector<Run> &runs) {
  std::vector<std::vector<std::string>> lines;
  for (const Run &run : runs) {
    absl::StatusOr<std::vector<std::string>> read = LinesOf(run.log);
    if (!read.ok()) return read.status();
    lines.push_back(*std::move(read));
  }
  std::vector<std::string> common = lines.front();
  for (const std::vector<std::string> &run : lines) {
    std::vector<std::string> both;
    absl::c_set_intersection(common, run, std::back_inserter(both));
    common = std::move(both);
  }
  std::string problem;
  for (size_t i = 0; i < runs.size(); ++i) {
    std::vector<std::string> extra = Beyond(lines[i], common);
    if (extra.empty()) continue;
    absl::StrAppend(&problem, "\n  ", runs[i].name, " only:");
    for (size_t n = 0; n < extra.size() && n < kLinesPerRun; ++n) {
      absl::StrAppend(&problem, "\n    ", extra[n]);
    }
    if (extra.size() > kLinesPerRun) {
      absl::StrAppend(&problem, "\n    ... and ", extra.size() - kLinesPerRun,
                      " more");
    }
  }
  return problem;
}

// What `Groups` returns: the runs of each target directory (the path below
// the testlogs) and shard, in path order.
using RunGroups =
    std::map<std::pair<std::string, std::string>, std::vector<Run>>;

absl::StatusOr<RunGroups> Groups(std::string_view root) {
  absl::StatusOr<std::vector<std::string>> tree = testonly::ListTree(root);
  if (!tree.ok()) return tree.status();
  RunGroups groups;
  for (const std::string &path : *tree) {
    size_t slash = path.rfind('/');
    std::string shard;
    std::string run;
    if (!ParseRunDirectory(path.substr(slash + 1), &shard, &run)) continue;
    groups[{path.substr(0, slash), shard}].push_back(
        {.name = run, .log = absl::StrCat(path, "/test.log")});
  }
  return groups;
}

}  // namespace

std::vector<std::string> VerdictLines(std::string_view log) {
  std::vector<std::string> out;
  for (std::string_view raw : absl::StrSplit(log, '\n')) {
    std::string line = Without(
        std::regex_replace(std::string(raw), Colour(), ""), kLoadStarved);
    if (!std::regex_search(line, Verdict())) continue;
    out.push_back(std::regex_replace(line, Varying(), "<t>"));
  }
  absl::c_sort(out);
  return out;
}

absl::StatusOr<std::vector<std::string>> Compare(std::string_view testlogs) {
  absl::StatusOr<RunGroups> groups = Groups(testlogs);
  if (!groups.ok()) return groups.status();
  std::vector<std::string> problems;
  for (const auto &[key, runs] : *groups) {
    if (runs.size() < kLeastRuns) continue;
    absl::StatusOr<std::string> problem = Disagreement(runs);
    if (!problem.ok()) return problem.status();
    if (problem->empty()) continue;
    problems.push_back(absl::StrCat(Describe(testlogs, key.first, key.second),
                                    ": verdicts differ between runs",
                                    *problem));
  }
  return problems;
}

}  // namespace dcfs::noisy_verdicts
