// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/atime_survey.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// What Bazel prints before each test's output, after a run of '='.
constexpr std::string_view kTestOutputFor = "Test output for ";
constexpr std::string_view kDone =
    "Model checking completed. No error has been found.";
// TLC's last states line, "G states generated, D distinct states found, 0
// states left on queue.": its progress lines have commas in the counts and a
// rate after each.
constexpr std::string_view kGenerated = " states generated, ";
constexpr std::string_view kDistinct =
    " distinct states found, 0 states left on queue.";
// The lines atime_matrix.tla's Observe prints: <<"violated", "P">>,
// <<"max", "C", N>> and, in a reach witness, <<"reached", ...>>.
constexpr std::string_view kViolatedPrefix = R"(<<"violated", ")";
constexpr std::string_view kViolatedSuffix = R"(">>)";
constexpr std::string_view kMaxPrefix = R"(<<"max", ")";
constexpr std::string_view kMaxSeparator = R"(", )";
constexpr std::string_view kReached = R"(<<"reached", )";
// The widest line atime_results.bzl may have: repo_shape's long_lines check
// holds a .bzl file to MAX_COLUMNS = 80 (tools/repo_shape.py).
constexpr size_t kColumns = 80;

constexpr std::string_view kPreamble =
    R"(# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What TLC printed for each access-time run (atime_matrix.bzl).

Each entry is (violated, maxima, states, reached): the properties
atime_matrix.tla's Observe found violated; the counters' maxima (cache
fsyncs, spin-ups, sync periods waited, held fds) over a run of two
accesses, one mutation and one power loss, where a 6 is the model's
saturation (SatMax) and reads "at least 6"; the states TLC generated
and the distinct ones; and the reach lines it printed. The tests check
each: a property recorded as holding is an invariant, a violated one's
line must be printed, each maximum is a bound and its line must be
printed when it is above 0, and so must the final states line and each
reach line.

//tools:atime_results writes this file from a survey's logs; do not
edit it. atime_matrix.bzl's docstring says how to run a survey.
"""

ATIME_RESULTS = {
)";

// One test's output: its label and its lines.
struct Section {
  std::string_view label;
  std::vector<std::string_view> lines = {};
};

// The test outputs in `log`, in its order; the lines before the first are
// Bazel's own.
std::vector<Section> Sections(std::string_view log) {
  std::vector<Section> sections;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    size_t at = line.find(kTestOutputFor);
    if (line.starts_with('=') && at != std::string_view::npos &&
        line.ends_with(':')) {
      std::string_view label = line.substr(at + kTestOutputFor.size());
      label.remove_suffix(1);
      sections.push_back({.label = label});
    } else if (!sections.empty()) {
      sections.back().lines.push_back(line);
    }
  }
  return sections;
}

// The final states line's counts, or nullopt for any other line.
std::optional<std::pair<int64_t, int64_t>> StatesLine(std::string_view line) {
  if (!absl::ConsumeSuffix(&line, kDistinct)) return std::nullopt;
  std::vector<std::string_view> counts =
      absl::StrSplit(line, absl::MaxSplits(kGenerated, 1));
  int64_t generated = 0;
  int64_t distinct = 0;
  if (counts.size() != 2 || !absl::SimpleAtoi(counts[0], &generated) ||
      !absl::SimpleAtoi(counts[1], &distinct)) {
    return std::nullopt;
  }
  return std::pair(generated, distinct);
}

// The index of `name` in `names`, a list of what `kind` names; an error
// naming the run for a name not in it.
template <size_t kSize>
absl::StatusOr<size_t> IndexIn(const std::array<std::string_view, kSize> &names,
                               std::string_view name, std::string_view kind,
                               std::string_view label) {
  auto found = absl::c_find(names, name);
  if (found == names.end()) {
    return InvalidArgumentErrorBuilder()
           << label << ": no " << kind << " " << name;
  }
  return static_cast<size_t>(found - names.begin());
}

// A `<<"violated", "P">>` line's property; nullopt for any other line.
std::optional<std::string_view> Violated(std::string_view line) {
  if (!absl::ConsumePrefix(&line, kViolatedPrefix) ||
      !absl::ConsumeSuffix(&line, kViolatedSuffix)) {
    return std::nullopt;
  }
  return line;
}

// A `<<"max", "C", N>>` line's counter and value as printed; nullopt for any
// other line.
std::optional<std::pair<std::string_view, std::string_view>> Maximum(
    std::string_view line) {
  if (!absl::ConsumePrefix(&line, kMaxPrefix) ||
      !absl::ConsumeSuffix(&line, ">>")) {
    return std::nullopt;
  }
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(line, absl::MaxSplits(kMaxSeparator, 1));
  return parts;
}

// Raises the run's maximum of the counter that `maximum` names.
absl::Status AddMaximum(
    std::string_view label,
    const std::pair<std::string_view, std::string_view> &maximum,
    AtimeRunResult &result) {
  ASSIGN_OR_RETURN(size_t index,
                   IndexIn(kAtimeCounters, maximum.first, "counter", label));
  int64_t value = 0;
  if (!absl::SimpleAtoi(maximum.second, &value)) {
    return InvalidArgumentErrorBuilder()
           << label << ": not a maximum of " << maximum.first << ": "
           << maximum.second;
  }
  result.maxima.at(index) = std::max(result.maxima.at(index), value);
  return absl::OkStatus();
}

// What a run's lines have said so far.
struct Reading {
  std::array<bool, kAtimeProperties.size()> violated{};
  AtimeRunResult result;
  bool done = false;     // TLC printed kDone
  bool counted = false;  // and its final states line
};

// Adds what `line` of the run `label` says to `reading`.
absl::Status ReadLine(std::string_view label, std::string_view line,
                      Reading &reading) {
  if (std::optional<std::string_view> property = Violated(line)) {
    ASSIGN_OR_RETURN(size_t index,
                     IndexIn(kAtimeProperties, *property, "property", label));
    reading.violated.at(index) = true;
    return absl::OkStatus();
  }
  if (std::optional<std::pair<std::string_view, std::string_view>> maximum =
          Maximum(line)) {
    return AddMaximum(label, *maximum, reading.result);
  }
  if (line.starts_with(kReached)) {
    if (!absl::c_linear_search(reading.result.reached, line)) {
      reading.result.reached.emplace_back(line);
    }
    return absl::OkStatus();
  }
  if (line == kDone) {
    reading.done = true;
    return absl::OkStatus();
  }
  std::optional<std::pair<int64_t, int64_t>> states = StatesLine(line);
  if (!states) return absl::OkStatus();
  if (reading.counted) {
    return InvalidArgumentErrorBuilder() << label << ": two final states lines";
  }
  reading.counted = true;
  std::tie(reading.result.generated, reading.result.distinct) = *states;
  return absl::OkStatus();
}

// One section's run.
absl::StatusOr<AtimeRunResult> ParseSection(const Section &section) {
  Reading reading;
  for (std::string_view line : section.lines) {
    RETURN_IF_ERROR(ReadLine(section.label, line, reading));
  }
  if (!reading.done || !reading.counted) {
    return InvalidArgumentErrorBuilder()
           << section.label << ": TLC did not finish (no line " << kDone
           << ", or no final states line)";
  }
  for (size_t i = 0; i < kAtimeProperties.size(); ++i) {
    if (reading.violated.at(i)) {
      reading.result.violated.emplace_back(kAtimeProperties.at(i));
    }
  }
  return std::move(reading.result);
}

// `items` as a Starlark list of strings quoted with `quote`.
std::string List(const std::vector<std::string> &items, char quote) {
  return absl::StrCat(
      "[",
      absl::StrJoin(items, ", ",
                    [quote](std::string *out, const std::string &item) {
                      absl::StrAppend(out, std::string_view(&quote, 1), item,
                                      std::string_view(&quote, 1));
                    }),
      "]");
}

// One entry of ATIME_RESULTS, with its newline.
std::string Entry(const std::string &name, const AtimeRunResult &result) {
  std::string violated = List(result.violated, '"');
  std::string maxima =
      absl::StrCat("(", absl::StrJoin(result.maxima, ", "), ")");
  std::string states =
      absl::StrCat("(", result.generated, ", ", result.distinct, ")");
  std::string reached = List(result.reached, '\'');
  std::string one = absl::StrCat("    \"", name, "\": (", violated, ", ",
                                 maxima, ", ", states, ", ", reached, "),");
  if (one.size() <= kColumns) return absl::StrCat(one, "\n");
  std::string entry = absl::StrCat("    \"", name, "\": (\n");
  std::string violated_line = absl::StrCat("        ", violated, ",");
  if (violated_line.size() <= kColumns) {
    absl::StrAppend(&entry, violated_line, "\n");
  } else {
    absl::StrAppend(&entry, "        [\n");
    for (const std::string &property : result.violated) {
      absl::StrAppend(&entry, "            \"", property, "\",\n");
    }
    absl::StrAppend(&entry, "        ],\n");
  }
  absl::StrAppend(&entry, "        ", maxima, ",\n", "        ", states, ",\n",
                  "        ", reached, ",\n", "    ),\n");
  return entry;
}

}  // namespace

absl::StatusOr<AtimeResults> ParseAtimeRuns(std::span<const std::string> logs) {
  AtimeResults results;
  for (const std::string &log : logs) {
    for (const Section &section : Sections(log)) {
      std::string_view name = section.label;
      std::string_view::size_type colon = name.rfind(':');
      if (colon != std::string_view::npos) name.remove_prefix(colon + 1);
      if (!absl::ConsumeSuffix(&name, "_test")) {
        return InvalidArgumentErrorBuilder()
               << section.label << ": not a test's name (NAME_test)";
      }
      ASSIGN_OR_RETURN(AtimeRunResult result, ParseSection(section));
      if (!results.try_emplace(name, std::move(result)).second) {
        return InvalidArgumentErrorBuilder()
               << name << ": two runs in the logs";
      }
    }
  }
  if (results.empty()) {
    return InvalidArgumentErrorBuilder() << "the logs hold no test's output";
  }
  return results;
}

absl::StatusOr<std::string> FormatAtimeResults(const AtimeResults &results) {
  std::string text(kPreamble);
  for (const auto &[name, result] : results) {
    for (const std::string &line : result.reached) {
      if (absl::StrContains(line, '\'') || absl::StrContains(line, '\\')) {
        return InvalidArgumentErrorBuilder()
               << name
               << ": a reach line with a quote or a backslash: " << line;
      }
    }
    absl::StrAppend(&text, Entry(name, result));
  }
  absl::StrAppend(&text, "}\n");
  return text;
}

}  // namespace dcfs
