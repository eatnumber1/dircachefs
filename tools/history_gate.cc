// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/history_gate.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/command_runner.h"
#include "tools/verdict_lines.h"

namespace dcfs::history_gate {
namespace {

// What a reason names: the tag, or a need of test/qemu/test_needs.txt (its
// vocabulary, spelled here because the list may not be in the tree yet).
constexpr std::array<std::string_view, 5> kNeeds = {
    "no-remote-exec", "smp", "real_time", "stable_timing", "cpus_faster"};

// How many lines of a failing test's log the gate shows: chosen, enough for
// the assertion that failed and what led to it.
constexpr size_t kLogTailLines = 20;
// How many failing verdict lines of a log the gate shows: chosen, a page of
// them, so that a test that fails many cases still names the first ones.
constexpr size_t kVerdictLines = 30;
// Seconds over which a test is listed as slow: a report only, chosen.
constexpr double kSlowSeconds = 300;

// A character of a word of the reason: the complement of
// `[^A-Za-z0-9_-]`.
bool IsWordChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '-';
}

std::vector<std::string_view> Lines(std::string_view text) {
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

// The label that starts a Bazel summary line, or empty.
std::string_view LabelOf(std::string_view line) {
  if (!absl::StartsWith(line, "//")) return "";
  return line.substr(0, line.find(' '));
}

bool IsRepoShapeList(std::string_view path) {
  constexpr std::string_view kPrefix = "tools/repo_shape_";
  constexpr std::string_view kSuffix = ".txt";
  if (!absl::ConsumePrefix(&path, kPrefix) ||
      !absl::ConsumeSuffix(&path, kSuffix)) {
    return false;
  }
  return !path.empty() && absl::c_all_of(path, [](char c) {
    return (c >= 'a' && c <= 'z') || c == '_';
  });
}

}  // namespace

bool IsNoCode(std::string_view path) {
  return absl::EndsWith(path, ".md") || absl::StartsWith(path, "docs/") ||
         IsRepoShapeList(path);
}

bool NamesANeed(std::string_view reason) {
  for (std::string_view need : kNeeds) {
    for (size_t at = reason.find(need); at != std::string_view::npos;
         at = reason.find(need, at + 1)) {
      bool before = at == 0 || !IsWordChar(reason[at - 1]);
      size_t end = at + need.size();
      if (before && (end == reason.size() || !IsWordChar(reason[end]))) {
        return true;
      }
    }
  }
  return false;
}

std::vector<std::string> DeferredRefusals(
    std::string_view commit, std::string_view reason,
    const std::vector<std::string> &changed) {
  std::string_view shortened = commit.substr(0, command::kShortIdLength);
  for (const std::string &path : changed) {
    if (absl::StartsWith(path, "dcfs/")) {
      return {absl::StrCat(shortened, ": ", kDeferred,
                           ": covers only work that moves tests off this "
                           "machine, and this commit changes ",
                           path)};
    }
  }
  if (!NamesANeed(reason)) {
    return {absl::StrCat(shortened, ": the reason of ", kDeferred,
                         ": must name no-remote-exec or a need (",
                         absl::StrJoin(kNeeds, ", "), "): '", reason, "'")};
  }
  bool code = absl::c_any_of(
      changed, [](const std::string &path) { return !IsNoCode(path); });
  bool qemu = absl::c_any_of(changed, [](const std::string &path) {
    return absl::StartsWith(path, "test/qemu/") ||
           absl::StartsWith(path, "third_party/linux/");
  });
  if (code && !qemu) {
    return {absl::StrCat(shortened, ": ", kDeferred,
                         ": needs a change under test/qemu or "
                         "third_party/linux")};
  }
  return {};
}

bool IsDiffCoverageFile(std::string_view path) {
  if (!absl::StartsWith(path, "tools/") ||
      absl::StartsWith(path, "tools/agents/")) {
    return false;
  }
  return absl::EndsWith(path, ".cc") || absl::EndsWith(path, ".h");
}

std::string SourceLabel(std::string_view package, std::string_view path) {
  if (!package.empty()) path.remove_prefix(package.size() + 1);
  return absl::StrCat("//", package, ":", path);
}

std::vector<std::string> ReadRoots(std::string_view text) {
  std::vector<std::string> roots;
  bool inside = false;
  for (std::string_view line : Lines(text)) {
    if (line == "TEST_ROOT_PACKAGES = [") {
      inside = true;
      continue;
    }
    if (line == "]") inside = false;
    if (!inside) continue;
    std::string_view entry = absl::StripAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&entry, "\"") ||
        !absl::ConsumeSuffix(&entry, ",")) {
      continue;
    }
    if (!absl::ConsumeSuffix(&entry, "\"")) continue;
    roots.push_back(absl::StrCat("//", entry, ":every_test"));
  }
  return roots;
}

std::optional<Counts> ExecutedCounts(std::string_view output) {
  std::optional<Counts> found;
  for (std::string_view line : Lines(output)) {
    // `Executed N out of M test(s)...`
    if (!absl::ConsumePrefix(&line, "Executed ")) continue;
    Counts counts;
    std::string_view run = line.substr(0, line.find(' '));
    if (!absl::SimpleAtoi(run, &counts.run)) continue;
    line.remove_prefix(run.size());
    if (!absl::ConsumePrefix(&line, " out of ")) continue;
    std::string_view total =
        line.substr(0, line.find_first_not_of("0123456789"));
    if (!absl::SimpleAtoi(total, &counts.total)) continue;
    found = counts;  // the last such line
  }
  return found;
}

std::vector<std::string> FailedTargets(std::string_view output) {
  std::vector<std::string> failed;
  for (std::string_view line : Lines(output)) {
    std::string_view label = LabelOf(line);
    if (label.empty()) continue;
    std::string_view rest = line.substr(label.size());
    if (rest.empty() || rest[0] != ' ') continue;
    rest = absl::StripLeadingAsciiWhitespace(rest);
    for (std::string_view verdict : {"FAILED", "TIMEOUT"}) {
      std::string_view after = rest;
      if (absl::ConsumePrefix(&after, verdict) &&
          (after.empty() || after[0] == ' ')) {
        failed.emplace_back(label);
      }
    }
  }
  return failed;
}

std::vector<std::string> FailedBuilds(std::string_view output) {
  constexpr std::string_view kRule = "rule target ";
  constexpr std::string_view kExit = ": (Exit ";
  std::vector<std::string> failed;
  for (std::string_view line : Lines(output)) {
    if (!absl::ConsumePrefix(&line, "ERROR: ") ||
        absl::StartsWith(line, "Build did NOT complete")) {
      continue;
    }
    std::string_view what = line.substr(0, line.find(kExit));
    size_t rule = line.find(kRule);
    if (rule != std::string_view::npos) {
      what = line.substr(rule + kRule.size());
      what = what.substr(0, what.find(')'));
    }
    if (!absl::c_linear_search(failed, what)) failed.emplace_back(what);
  }
  return failed;
}

std::string InvocationLink(std::string_view output) {
  constexpr std::string_view kPrefix = "INFO: Streaming build results to: ";
  std::string link;
  for (std::string_view line : Lines(output)) {
    if (!absl::ConsumePrefix(&line, kPrefix)) continue;
    if (absl::StartsWith(line, "https://") && !absl::StrContains(line, ' ')) {
      link = std::string(line);
    }
  }
  return link;
}

namespace {

// The lines of the log of `target` in `output` (the last attempt): between a
// `Test output for` line and a rule of = signs.
std::vector<std::string> LogLines(std::string_view target,
                                  std::string_view output) {
  std::string header =
      absl::StrCat("==================== Test output for ", target);
  std::vector<std::string> lines;
  bool inside = false;
  for (std::string_view line : Lines(output)) {
    if (absl::StartsWith(line, header) &&
        (absl::StartsWith(line.substr(header.size()), ":") ||
         absl::StartsWith(line.substr(header.size()), " ("))) {
      inside = true;
      lines.clear();
      continue;
    }
    if (inside && !line.empty() &&
        line.find_first_not_of('=') == std::string_view::npos) {
      inside = false;
      continue;
    }
    if (inside) lines.emplace_back(line);
  }
  return lines;
}

}  // namespace

std::vector<std::string> LogTail(std::string_view target,
                                 std::string_view output) {
  std::vector<std::string> lines = LogLines(target, output);
  if (lines.size() > kLogTailLines) {
    lines.erase(lines.begin(), lines.end() - kLogTailLines);
  }
  return lines;
}

std::vector<std::string> FailingVerdicts(std::string_view target,
                                         std::string_view output) {
  std::vector<std::string> found;
  for (const std::string &raw : LogLines(target, output)) {
    std::string line = verdict_lines::WithoutColour(raw);
    if (verdict_lines::IsFailure(line) && !absl::c_linear_search(found, line)) {
      found.push_back(std::move(line));
    }
  }
  if (found.size() > kVerdictLines) {
    size_t more = found.size() - kVerdictLines;
    found.resize(kVerdictLines);
    found.push_back(absl::StrCat("... and ", more, " more"));
  }
  return found;
}

bool IsShownLine(std::string_view line) {
  constexpr std::array<std::string_view, 5> kPrefixes = {
      "ERROR", "FAIL", "Executed", "INFO: Build",
      "INFO: Streaming build results to: "};
  constexpr std::array<std::string_view, 6> kVerdicts = {
      "FAILED", "TIMEOUT", "FLAKY", "NO STATUS", "SKIPPED", "INCOMPLETE"};
  if (absl::c_any_of(kPrefixes, [&](std::string_view prefix) {
        return absl::StartsWith(line, prefix);
      })) {
    return true;
  }
  if (absl::StrContains(line, "Missing API key") ||
      absl::StrContains(line, "is incompatible")) {
    return true;
  }
  std::string_view label = LabelOf(line);
  if (label.empty() || label.size() == line.size() ||
      line[label.size()] != ' ') {
    return false;
  }
  std::string_view rest =
      absl::StripLeadingAsciiWhitespace(line.substr(label.size()));
  return absl::c_any_of(kVerdicts, [&](std::string_view verdict) {
    return absl::StartsWith(rest, verdict);
  });
}

namespace {

// The seconds of a Bazel summary line of a test that ran, `LABEL VERDICT in
// N.Ns`, and its label; a cached result (`(cached) PASSED`) is none, as it did
// not run.
std::optional<std::pair<std::string_view, std::string_view>> RunSeconds(
    std::string_view line) {
  std::string_view label = LabelOf(line);
  if (label.empty()) return std::nullopt;
  std::string_view rest =
      absl::StripLeadingAsciiWhitespace(line.substr(label.size()));
  rest = absl::StripTrailingAsciiWhitespace(rest);
  // `[A-Z]+ +(.* )?in ([0-9.]+)s`: a verdict word comes first.
  size_t word = 0;
  while (word < rest.size() && rest[word] >= 'A' && rest[word] <= 'Z') ++word;
  if (word == 0 || word >= rest.size() || rest[word] != ' ' ||
      !absl::ConsumeSuffix(&rest, "s")) {
    return std::nullopt;
  }
  constexpr std::string_view kIn = " in ";
  size_t in = rest.rfind(kIn);
  if (in == std::string_view::npos || in < word) return std::nullopt;
  std::string_view number = rest.substr(in + kIn.size());
  if (number.empty() ||
      number.find_first_not_of("0123456789.") != std::string_view::npos) {
    return std::nullopt;
  }
  return std::pair{label, number};
}

}  // namespace

std::vector<std::string> SlowTests(const std::vector<std::string> &outputs) {
  struct Slow {
    double seconds = 0;
    std::string text;
    std::string label;
  };
  std::vector<Slow> slow;
  for (const std::string &output : outputs) {
    for (std::string_view line : Lines(output)) {
      std::optional<std::pair<std::string_view, std::string_view>> ran =
          RunSeconds(line);
      double seconds = 0;
      if (ran.has_value() && absl::SimpleAtod(ran->second, &seconds) &&
          seconds > kSlowSeconds) {
        slow.push_back({.seconds = seconds,
                        .text = std::string(ran->second),
                        .label = std::string(ran->first)});
      }
    }
  }
  absl::c_stable_sort(
      slow, [](const Slow &a, const Slow &b) { return a.seconds > b.seconds; });
  std::vector<std::string> report;
  std::vector<std::string> seen;
  for (const Slow &entry : slow) {
    if (absl::c_linear_search(seen, entry.label)) continue;
    seen.push_back(entry.label);
    report.push_back(absl::StrCat(entry.label, " ", entry.text));
  }
  return report;
}

}  // namespace dcfs::history_gate
