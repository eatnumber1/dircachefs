// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/gate_trace_validate.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace dcfs {
namespace {

// The program's name in the lines it prints.
constexpr std::string_view kName = "gate_trace_validate: ";

// TLC's exit status for a violation of an invariant (tlc2.output.EC:
// ExitStatus.VIOLATION_SAFETY).
constexpr int kTlcInvariantViolated = 12;

// How many lines of TLC's output an error shows: enough for its message and
// the stack above it.
// chosen: no source gives a number; the lines of an error are all that is
// read.
constexpr size_t kErrorTailLines = 40;

// TLC's own progress lines, which say nothing of an error.
bool IsLoadingLine(std::string_view line) {
  return absl::StartsWith(line, "Loading") ||
         absl::StartsWith(line, "Parsing") ||
         absl::StartsWith(line, "Semantic");
}

std::optional<int64_t> Depth(std::string_view output) {
  constexpr std::string_view kPrefix =
      "The depth of the complete state graph search is ";
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!absl::ConsumePrefix(&line, kPrefix)) continue;
    int64_t depth = 0;
    if (absl::SimpleAtoi(line.substr(0, line.find('.')), &depth)) return depth;
  }
  return std::nullopt;
}

// The action and the states it generated, from a line of TLC's coverage:
// `<T_Launch line 96, col 1 to line 96, col 20 of module GateTrace>: 3:5`.
std::optional<std::pair<std::string, int64_t>> CoverageLine(
    std::string_view line) {
  if (!absl::ConsumePrefix(&line, "<T_")) return std::nullopt;
  size_t space = line.find(" line ");
  constexpr std::string_view kCounts = ">: ";
  size_t close = line.rfind(kCounts);
  if (space == std::string_view::npos || close == std::string_view::npos ||
      close < space) {
    return std::nullopt;
  }
  std::string_view name = line.substr(0, space);
  for (char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c)) == 0) return std::nullopt;
  }
  // `distinct:generated`: the states the action generated, how many of them
  // new; the first is the count the trace validation adds up.
  std::vector<std::string_view> counts =
      absl::StrSplit(line.substr(close + kCounts.size()), ':');
  int64_t distinct = 0;
  int64_t generated = 0;
  if (counts.size() != 2 || !absl::SimpleAtoi(counts[0], &distinct) ||
      !absl::SimpleAtoi(counts[1], &generated)) {
    return std::nullopt;
  }
  return std::pair(absl::StrCat("T_", name), distinct);
}

std::string Line(std::string_view text, int64_t number) {
  if (number < 1) return "";
  int64_t at = 1;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (at++ == number) return std::string(line);
  }
  return "";
}

// `Name(s)` for each action called in `text`: the capital letter that starts
// the identifier before "(s)".
void CollectActions(std::string_view text, std::set<std::string> *actions) {
  constexpr std::string_view kCall = "(s)";
  for (size_t at = text.find(kCall); at != std::string_view::npos;
       at = text.find(kCall, at + kCall.size())) {
    size_t first = at;
    while (first > 0 &&
           std::isalpha(static_cast<unsigned char>(text[first - 1])) != 0) {
      --first;
    }
    while (first < at &&
           std::isupper(static_cast<unsigned char>(text[first])) == 0) {
      ++first;
    }
    if (first < at) {
      actions->insert(std::string(text.substr(first, at - first)));
    }
  }
}

// gate.tla's next-state relation, which makes the actions of the model the
// calls of Step(s) and Outside(s).
constexpr std::string_view kNextRelation =
    R"(\E s \in Sups : Step(s) \/ Outside(s))";

// The actions Step(s) and Outside(s) call in gate.tla: their lines below the
// definition, until a line that starts with a letter (the next definition).
//
// The model is read as text, not through SANY (third_party/tlaplus/sany, which
// spec_check uses), which would start a JVM for each check. Text is enough
// here because the map check is only a completeness check of the model's
// actions (the traces themselves are TLC's), and the one way the text could
// miss an action is a Next that calls one outside Step and Outside:
// UnmappedActions fails the check unless Next is the line kNextRelation.
std::set<std::string> ModelActions(std::string_view gate_tla) {
  std::set<std::string> actions;
  bool on = false;
  for (std::string_view line : absl::StrSplit(gate_tla, '\n')) {
    if (absl::StartsWith(line, "Step(s) ==") ||
        absl::StartsWith(line, "Outside(s) ==")) {
      on = true;
      continue;
    }
    if (!line.empty() &&
        std::isalpha(static_cast<unsigned char>(line[0])) != 0) {
      on = false;
    }
    if (on) CollectActions(line, &actions);
  }
  return actions;
}

// The T_ actions GateTrace.tla defines: the lines `T_Name ==`.
std::set<std::string> TraceActions(std::string_view trace_tla) {
  std::set<std::string> actions;
  for (std::string_view line : absl::StrSplit(trace_tla, '\n')) {
    if (!absl::StartsWith(line, "T_")) continue;
    size_t end = 2;
    while (end < line.size() &&
           std::isalpha(static_cast<unsigned char>(line[end])) != 0) {
      ++end;
    }
    if (absl::StartsWith(line.substr(end), " ==")) {
      actions.insert(std::string(line.substr(0, end)));
    }
  }
  return actions;
}

struct MapLine {
  std::string model;
  std::string trace;
  std::string reason;
};

std::vector<MapLine> MapLines(std::string_view map) {
  std::vector<MapLine> lines;
  for (std::string_view line : absl::StrSplit(map, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    MapLine entry;
    entry.model = std::string(fields[0]);
    if (fields.size() > 1) entry.trace = std::string(fields[1]);
    if (fields.size() > 2) {
      entry.reason = absl::StrJoin(fields.begin() + 2, fields.end(), " ");
    }
    lines.push_back(std::move(entry));
  }
  return lines;
}

// The keys of GateTraceOptions' strings, each with the member it sets.
constexpr std::array<
    std::pair<std::string_view, std::string GateTraceOptions::*>, 11>
    kFields = {{{"test", &GateTraceOptions::test},
                {"spec", &GateTraceOptions::spec},
                {"model", &GateTraceOptions::model},
                {"trace_env", &GateTraceOptions::trace_env},
                {"java", &GateTraceOptions::java},
                {"classpath", &GateTraceOptions::classpath},
                {"spec_dir", &GateTraceOptions::spec_dir},
                {"actions", &GateTraceOptions::actions},
                {"cfg", &GateTraceOptions::cfg},
                {"reject_trace", &GateTraceOptions::reject_trace},
                {"reject_event", &GateTraceOptions::reject_event}}};

constexpr std::array<std::string_view, 5> kRequired = {
    "test", "java", "classpath", "spec_dir", "actions"};

// Sets what the line `key=value` says in `options` and notes the key in `seen`.
absl::Status SetOption(std::string_view line, GateTraceOptions *options,
                       std::set<std::string_view> *seen) {
  size_t equals = line.find('=');
  if (equals == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "not key=value: " << line;
  }
  std::string_view key = line.substr(0, equals);
  std::string value(line.substr(equals + 1));
  seen->insert(key);
  if (key == "test_filter") {
    options->test_filters.push_back(value);
    return absl::OkStatus();
  }
  for (const auto &[name, field] : kFields) {
    if (name == key) {
      options->*field = value;
      return absl::OkStatus();
    }
  }
  return InvalidArgumentErrorBuilder() << "unknown key: " << key;
}

// The first line of TLC's output that names the invariant it found false.
std::string InvariantLine(std::string_view output) {
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (absl::StartsWith(line, "Error: Invariant ") &&
        absl::StrContains(line, " is violated")) {
      return std::string(line);
    }
  }
  return "";
}

// The end of TLC's output, without its progress lines.
std::string ErrorTail(std::string_view output) {
  std::vector<std::string_view> kept;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (!IsLoadingLine(line)) kept.push_back(line);
  }
  std::span<const std::string_view> tail(kept);
  if (tail.size() > kErrorTailLines) tail = tail.last(kErrorTailLines);
  return absl::StrJoin(tail, "\n");
}

// What the coverage lines of TLC's output add up to, by action.
std::map<std::string, int64_t> Coverage(std::string_view output) {
  std::map<std::string, int64_t> taken;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (std::optional<std::pair<std::string, int64_t>> action =
            CoverageLine(line)) {
      taken[action->first] += action->second;
    }
  }
  return taken;
}

// The actions of the model and of the trace spec that the map leaves out.
std::vector<std::string> UnmappedActions(std::string_view name,
                                         const std::vector<MapLine> &lines,
                                         std::string_view gate_tla,
                                         std::string_view trace_tla,
                                         std::string_view model_file,
                                         std::string_view trace_file) {
  std::set<std::string> mapped_model;
  std::set<std::string> mapped_trace;
  for (const MapLine &line : lines) {
    mapped_model.insert(line.model);
    if (absl::StartsWith(line.trace, "T_")) mapped_trace.insert(line.trace);
  }
  std::vector<std::string> failures;
  if (!absl::StrContains(gate_tla,
                         absl::StrCat("\nNext == ", kNextRelation, "\n"))) {
    failures.push_back(
        absl::StrCat(model_file, "'s Next is not `", kNextRelation, "`"));
  }
  for (const std::string &action : ModelActions(gate_tla)) {
    if (!mapped_model.contains(action)) {
      failures.push_back(
          absl::StrCat(action, " of ", model_file, " is not in ", name));
    }
  }
  for (const std::string &action : TraceActions(trace_tla)) {
    if (!mapped_trace.contains(action)) {
      failures.push_back(
          absl::StrCat(action, " of ", trace_file, " is not in ", name));
    }
  }
  return failures;
}

}  // namespace

absl::StatusOr<std::string> ReadTraceFile(std::string_view path) {
  return ReadFileToString(path);
}

absl::StatusOr<std::vector<std::string>> ListDirectoryNames(
    std::string_view path) {
  return ListDirectory(path);
}

std::string EnvironmentValue(std::string_view entries, std::string_view name) {
  for (std::string_view entry : absl::StrSplit(entries, '\0')) {
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return "";
}

absl::StatusOr<GateTraceOptions> ParseGateTraceOptions(std::string_view text) {
  GateTraceOptions options;
  std::set<std::string_view> seen;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    RETURN_IF_ERROR(SetOption(line, &options, &seen));
  }
  for (std::string_view key : kRequired) {
    if (!seen.contains(key)) {
      return InvalidArgumentErrorBuilder() << "missing key: " << key;
    }
  }
  return options;
}

TraceResult JudgeTrace(int tlc_status, std::string_view output,
                       std::string_view trace) {
  TraceResult result{.tlc_status = tlc_status};
  if (tlc_status == kTlcInvariantViolated) {
    // An invariant of the model is false in a state of the trace.
    result.verdict = TraceVerdict::kInvariant;
    result.event = InvariantLine(output);
    return result;
  }
  std::optional<int64_t> depth = Depth(output);
  if (tlc_status != 0 || !depth.has_value()) {
    result.verdict = TraceVerdict::kError;
    result.event = ErrorTail(output);
    return result;
  }
  result.taken = Coverage(output);
  result.depth = *depth;
  int64_t events = absl::c_count(trace, '\n');
  if (*depth == events + 1) {
    result.verdict = TraceVerdict::kValid;
    return result;
  }
  result.verdict = TraceVerdict::kUnexplained;
  result.event = Line(trace, *depth);
  result.previous = Line(trace, *depth - 1);
  return result;
}

std::string TraceTally::Add(std::string_view name, int64_t events,
                            const TraceResult &result) {
  bool expected_rejection = name == reject_trace_;
  switch (result.verdict) {
    case TraceVerdict::kError:
      ++errors_;
      return absl::StrCat(result.event, "\n", kName, "ERROR: TLC failed on ",
                          name, " (exit status ", result.tlc_status, ")\n");
    case TraceVerdict::kInvariant:
      if (expected_rejection) {
        rejected_as_expected_ = absl::StrContains(result.event, reject_event_);
        return absl::StrCat(kName, "rejected: ", name, ": ", result.event,
                            "\n");
      }
      ++invalid_;
      return absl::StrCat(kName, "INVALID: ", name, ": ", result.event, "\n");
    case TraceVerdict::kValid:
    case TraceVerdict::kUnexplained:
      break;
  }
  for (const auto &[action, count] : result.taken) taken_[action] += count;
  if (result.verdict == TraceVerdict::kValid) {
    if (expected_rejection) {
      ++invalid_;
      return absl::StrCat(kName, "FAIL: ", name,
                          " is valid; a rejection was expected\n");
    }
    ++valid_;
    return absl::StrCat(kName, "valid: ", name, " (", events, " events)\n");
  }
  std::string why =
      absl::StrCat("the model explains ", result.depth - 1, " of ", events,
                   " events; the first it cannot (event ", result.depth, "):");
  if (expected_rejection) {
    rejected_as_expected_ = absl::StrContains(result.event, reject_event_);
    return absl::StrCat(kName, "rejected: ", name, ": ", why, "\n  ",
                        result.event, "\n");
  }
  ++invalid_;
  std::string out = absl::StrCat(kName, "INVALID: ", name, ": ", why, "\n  ",
                                 result.event, "\n");
  if (result.depth >= 2) {
    absl::StrAppend(&out, "  after: ", result.previous, "\n");
  }
  return out;
}

std::string TraceTally::Summary() const {
  std::string out =
      absl::StrCat(kName,
                   "action coverage (over the traces that ended without a "
                   "TLC error):\n");
  for (const auto &[action, count] : taken_) {
    absl::StrAppend(&out, "  ", action, " ", count, "\n");
  }
  absl::StrAppend(&out, kName, valid_, " valid, ", invalid_, " invalid, ",
                  errors_, " TLC errors\n");
  return out;
}

bool TraceTally::Passed(const std::vector<std::string> &map_failures,
                        std::string *out) const {
  if (rejecting()) {
    if (rejected_as_expected_ && errors_ == 0) {
      absl::StrAppend(out, kName, "PASS: ", reject_trace_,
                      " was rejected as expected\n");
      return true;
    }
    absl::StrAppend(out, kName, "FAIL: expected ", reject_trace_,
                    " to be rejected at: ", reject_event_, "\n");
    return false;
  }
  for (const std::string &failure : map_failures) {
    absl::StrAppend(out, kName, "FAIL: ", failure, "\n");
  }
  if (invalid_ != 0 || errors_ != 0 || valid_ == 0 || !map_failures.empty()) {
    absl::StrAppend(out, kName, "FAIL\n");
    return false;
  }
  absl::StrAppend(out, kName, "PASS\n");
  return true;
}

std::vector<std::string> CheckActionMap(
    std::string_view name, std::string_view map, std::string_view gate_tla,
    std::string_view trace_tla, const std::map<std::string, int64_t> &taken,
    std::string_view model_file, std::string_view trace_file) {
  std::vector<MapLine> lines = MapLines(map);
  std::vector<std::string> failures =
      UnmappedActions(name, lines, gate_tla, trace_tla, model_file, trace_file);
  for (const MapLine &line : lines) {
    if (line.trace == "-" && line.reason.empty()) {
      failures.push_back(
          absl::StrCat(line.model, " has no event and no reason"));
    }
    if (!absl::StartsWith(line.trace, "T_")) continue;
    auto found = taken.find(line.trace);
    if (found == taken.end() || found->second == 0) {
      failures.push_back(absl::StrCat("no event of any trace took ", line.trace,
                                      " (", line.model, ")"));
    }
  }
  return failures;
}

}  // namespace dcfs
