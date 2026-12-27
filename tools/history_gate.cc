// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/history_gate.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/civil_time.h"
#include "simdjson.h"
#include "tools/test_label.h"
#include "tools/verdict_lines.h"
#include "tools/weakens.h"

namespace dcfs {
namespace {

// How many lines of a failing test's log the gate shows: chosen, enough for
// the assertion that failed and what led to it.
constexpr size_t kLogTailLines = 20;
// How many failing verdict lines of a log the gate shows: chosen, a page of
// them, so that a test that fails many cases still names the first ones.
constexpr size_t kVerdictLines = 30;
// Seconds over which a test is listed as slow: a report only, chosen.
constexpr double kSlowSeconds = 300;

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

}  // namespace

bool IsProductFile(std::string_view path) {
  return absl::StartsWith(path, "dcfs/") ||
         absl::StartsWith(path, "bedrock/") ||
         absl::StartsWith(path, "fusewire/");
}

bool BringsOwnTests(std::string_view path) {
  return !IsProductFile(path) && !absl::StartsWith(path, "tools/") &&
         (absl::EndsWith(path, ".cc") || absl::EndsWith(path, ".c") ||
          absl::EndsWith(path, ".sh"));
}

bool IsDiffCoverageFile(std::string_view path) {
  bool cpp = absl::EndsWith(path, ".cc") || absl::EndsWith(path, ".h");
  if (absl::StartsWith(path, "bench/") || IsProductFile(path)) return cpp;
  if (!absl::StartsWith(path, "tools/") ||
      absl::StartsWith(path, "tools/agents/") ||
      absl::StartsWith(path, "tools/kernel_bugs/")) {
    return false;
  }
  return cpp || absl::EndsWith(path, ".c");
}

std::vector<std::string> TestsThatCover(std::string_view file,
                                        const std::vector<std::string> &tests) {
  if (!absl::StartsWith(file, "bench/")) return tests;
  constexpr std::string_view kGuests = "//test/qemu:";
  constexpr std::string_view kBenchGuests = "//test/qemu:bench_";
  std::vector<std::string> kept;
  for (const std::string &test : tests) {
    if (!absl::StartsWith(test, kGuests) ||
        absl::StartsWith(test, kBenchGuests)) {
      kept.push_back(test);
    }
  }
  return kept;
}

std::vector<std::string> OpenProductFiles(
    std::string_view verdict, const std::vector<std::string> &judged) {
  absl::btree_set<std::string_view> named;
  for (std::string_view line : absl::StrSplit(verdict, '\n')) {
    if (absl::StrContains(line, ": listed in docs/coverage.md: ")) continue;
    named.insert(line.substr(0, line.find(':')));
  }
  std::vector<std::string> product;
  absl::c_copy_if(judged, std::back_inserter(product), IsProductFile);
  std::vector<std::string> open;
  absl::c_copy_if(
      product, std::back_inserter(open),
      [&named](const std::string &file) { return named.contains(file); });
  return open.empty() ? product : open;
}

CoverageRounds RoundsOf(const std::vector<std::string> &tests) {
  CoverageRounds rounds;
  for (const std::string &test : tests) {
    bool own = absl::StartsWith(test, "//dcfs:") ||
               absl::StartsWith(test, "//dcfs/") ||
               absl::StartsWith(test, "//fusewire:") ||
               absl::StartsWith(test, "//fusewire/");
    (own ? rounds.own : rounds.others).push_back(test);
  }
  return rounds;
}

// The field of a guest_limits.bzl row that is the median, from 0 (the class).
constexpr size_t kMedianField = 2;

absl::btree_map<std::string, double> MeasuredSeconds(
    std::string_view guest_limits) {
  absl::btree_map<std::string, double> seconds;
  for (std::string_view line : absl::StrSplit(guest_limits, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "\"//")) continue;
    size_t quote = line.find('"');
    if (quote == std::string_view::npos) continue;
    std::string label = absl::StrCat("//", line.substr(0, quote));
    std::string_view row = line.substr(quote + 1);
    if (!absl::ConsumePrefix(&row, ": (")) continue;
    std::vector<std::string_view> fields = absl::StrSplit(row, ',');
    double median = 0;
    if (fields.size() > kMedianField &&
        absl::SimpleAtod(absl::StripAsciiWhitespace(fields[kMedianField]),
                         &median)) {
      seconds[label] = median;
    }
  }
  return seconds;
}

std::vector<std::vector<std::string>> CoverageBatches(
    const std::vector<std::string> &tests, const BatchOrder &order,
    size_t first_size) {
  // (the group, whether it is unmeasured, its seconds, its label)
  auto key = [&order](const std::string &test) {
    auto found = order.seconds.find(test);
    bool measured = found != order.seconds.end();
    return std::tuple(absl::c_linear_search(order.range_own, test) ? 0 : 1,
                      measured ? 0 : 1, measured ? found->second : 0.0, test);
  };
  std::vector<std::string> sorted = tests;
  absl::c_sort(sorted, [&key](const std::string &a, const std::string &b) {
    return key(a) < key(b);
  });
  sorted.erase(std::ranges::unique(sorted).begin(), sorted.end());
  std::vector<std::vector<std::string>> batches;
  size_t size = first_size;
  for (size_t at = 0; at < sorted.size(); at += size, size *= 2) {
    size_t end = std::min(sorted.size(), at + size);
    batches.emplace_back(sorted.begin() + static_cast<std::ptrdiff_t>(at),
                         sorted.begin() + static_cast<std::ptrdiff_t>(end));
  }
  return batches;
}

std::vector<std::string> FirstErrors(std::string_view output, size_t limit) {
  std::vector<std::string_view> lines;
  for (std::string_view line : Lines(output)) lines.push_back(line);
  // A last error has no line after it: an empty one.
  lines.emplace_back();
  std::vector<std::string> errors;
  for (size_t at = 0; at + 1 < lines.size() && errors.size() < limit; ++at) {
    std::string_view line = lines[at];
    if (!absl::ConsumePrefix(&line, "ERROR: ") ||
        absl::StartsWith(line, "Build did NOT complete") ||
        absl::StartsWith(line, "Couldn't start the build")) {
      continue;
    }
    // A Starlark error's stack (`Traceback`, then indented frames) comes
    // before the message that says what is wrong.
    size_t next = at + 1;
    while (next + 1 < lines.size() &&
           (absl::StartsWith(lines[next], "Traceback") ||
            absl::StartsWith(lines[next], " ") ||
            absl::StartsWith(lines[next], "\t"))) {
      ++next;
    }
    std::string_view cause =
        absl::StartsWith(lines[next], "ERROR: ") ? "" : lines[next];
    std::string error =
        absl::StrCat(absl::StripTrailingAsciiWhitespace(line), " ", cause);
    absl::StripAsciiWhitespace(&error);
    errors.push_back(std::move(error));
  }
  return errors;
}

std::string SourceLabel(std::string_view package, std::string_view path) {
  if (!package.empty()) path.remove_prefix(package.size() + 1);
  return absl::StrCat("//", package, ":", path);
}

namespace {

// Whether `text` holds `name = "NAME"`, in either quote and with any spacing
// around the `=`, as a keyword argument (not the tail of a longer word).
bool NamesCall(std::string_view text, std::string_view name) {
  constexpr std::string_view kKeyword = "name";
  for (size_t at = text.find(kKeyword); at != std::string_view::npos;
       at = text.find(kKeyword, at + 1)) {
    if (at > 0 &&
        (absl::ascii_isalnum(static_cast<unsigned char>(text[at - 1])) ||
         text[at - 1] == '_')) {
      continue;
    }
    std::string_view rest =
        absl::StripLeadingAsciiWhitespace(text.substr(at + kKeyword.size()));
    if (!absl::ConsumePrefix(&rest, "=")) continue;
    rest = absl::StripLeadingAsciiWhitespace(rest);
    if (rest.empty() || (rest.front() != '"' && rest.front() != '\'')) continue;
    char quote = rest.front();
    rest.remove_prefix(1);
    if (absl::ConsumePrefix(&rest, name) &&
        absl::ConsumePrefix(&rest, std::string_view(&quote, 1))) {
      return true;
    }
  }
  return false;
}

}  // namespace

namespace {

// How much `line` opens the parentheses and brackets of a call: its `(` and
// `[` less its `)` and `]`, outside strings and comments.
int Nesting(std::string_view line) {
  int depth = 0;
  char quote = 0;
  for (char c : line) {
    if (quote != 0) {
      if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '#') {
      break;
    } else if (c == '(' || c == '[') {
      ++depth;
    } else if (c == ')' || c == ']') {
      --depth;
    }
  }
  return depth;
}

}  // namespace

std::vector<std::string> NamedCalls(
    std::string_view text, const std::vector<std::string_view> &names) {
  std::vector<std::string> calls;
  std::string current;
  int depth = 0;
  auto finish = [&] {
    if (absl::c_any_of(names, [&](std::string_view name) {
          return NamesCall(current, name);
        })) {
      calls.push_back(current);
    }
    current.clear();
  };
  for (std::string_view line : Lines(text)) {
    std::string_view code = absl::StripLeadingAsciiWhitespace(line);
    if (code.empty() || code.front() == '#') continue;
    if (depth <= 0) finish();
    absl::StrAppend(&current, line, "\n");
    depth = std::max(0, depth + Nesting(line));
  }
  finish();
  return calls;
}

namespace {

using Words = std::vector<std::string>;

// The words of each line of `text`, a .bazelrc, without comments and empty
// lines; a line that a backslash continues is one.
std::vector<Words> RcLines(std::string_view text) {
  std::vector<Words> lines;
  std::string joined = absl::StrReplaceAll(text, {{"\\\n", ""}});
  for (std::string_view line : Lines(joined)) {
    Words words = absl::StrSplit(line.substr(0, line.find('#')),
                                 absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (!words.empty()) lines.push_back(std::move(words));
  }
  return lines;
}

// Whether the line `words` is of the command `coverage`, or of any command for
// one of `configs`.
bool IsCoverageLine(const Words &words,
                    const absl::btree_set<std::string> &configs) {
  size_t colon = words.front().find(':');
  if (colon == std::string::npos) return words.front() == "coverage";
  return configs.contains(words.front().substr(colon + 1));
}

// The configurations that `words` names.
Words ConfigsOf(const Words &words) {
  Words configs;
  for (std::string_view word : words) {
    if (absl::ConsumePrefix(&word, "--config=")) configs.emplace_back(word);
  }
  return configs;
}

}  // namespace

std::vector<std::string> CoverageOptions(std::string_view text) {
  std::vector<Words> lines = RcLines(text);
  // The configurations named so far; each round over the lines adds those that
  // the ones before it name, and the last adds none.
  absl::btree_set<std::string> configs;
  std::vector<std::string> options;
  size_t known = 0;
  do {
    known = configs.size();
    options.clear();
    for (const Words &words : lines) {
      if (!IsCoverageLine(words, configs)) continue;
      options.push_back(absl::StrJoin(words, " "));
      Words named = ConfigsOf(words);
      configs.insert(named.begin(), named.end());
    }
  } while (configs.size() != known);
  return options;
}

std::vector<std::string> MissingInputs(std::string_view output) {
  constexpr std::string_view kMarker = "missing input file '";
  std::vector<std::string> files;
  for (std::string_view line : Lines(output)) {
    size_t at = line.find(kMarker);
    if (at == std::string_view::npos) continue;
    std::string_view label = line.substr(at + kMarker.size());
    label = label.substr(0, label.find('\''));
    if (!absl::c_linear_search(files, label)) files.emplace_back(label);
  }
  return files;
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

TestAttempts AttemptsOf(std::string_view output) {
  constexpr std::string_view kLost = "Lost inputs no longer available remotely";
  TestAttempts attempts;
  // The summary lines are read as ExecutedCounts reads them, each one an
  // attempt; the errors that name a lost input are counted besides.
  for (std::string_view line : Lines(output)) {
    if (absl::StartsWith(line, "ERROR: ") && absl::StrContains(line, kLost)) {
      ++attempts.lost_inputs;
    }
    std::optional<GateCounts> counts = ExecutedCounts(line);
    if (!counts.has_value()) continue;
    attempts.run.push_back(counts->run);
    attempts.total = counts->total;
  }
  return attempts;
}

std::optional<GateCounts> ExecutedCounts(std::string_view output) {
  std::optional<GateCounts> found;
  for (std::string_view line : Lines(output)) {
    // `Executed N out of M test(s)...`
    if (!absl::ConsumePrefix(&line, "Executed ")) continue;
    GateCounts counts;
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

std::string FormatScratchOwner(pid_t pid, std::string_view started) {
  return absl::StrCat(pid, " ", started, "\n");
}

std::optional<ScratchOwner> ParseScratchOwner(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(absl::StripAsciiWhitespace(text), ' ');
  ScratchOwner owner;
  int pid = 0;
  if (words.size() != 2 || !absl::SimpleAtoi(words[0], &pid) || pid <= 0 ||
      !absl::c_all_of(words[1], [](char c) { return c >= '0' && c <= '9'; })) {
    return std::nullopt;
  }
  owner.pid = pid;
  owner.started = std::string(words[1]);
  return owner;
}

std::optional<std::string> StartTimeOfStat(std::string_view stat_text) {
  // After `pid (comm) ` the fields are numbered from 3 (the state); the start
  // time is field 22, the 20th of those.
  constexpr size_t kStartedAfterComm = 19;
  size_t comm_end = stat_text.rfind(')');
  if (comm_end == std::string_view::npos) return std::nullopt;
  std::vector<std::string_view> fields = absl::StrSplit(
      absl::StripAsciiWhitespace(stat_text.substr(comm_end + 1)), ' ');
  if (fields.size() <= kStartedAfterComm || fields[kStartedAfterComm].empty()) {
    return std::nullopt;
  }
  return std::string(fields[kStartedAfterComm]);
}

std::string ScratchOwnerText(pid_t pid, std::string_view stat_text) {
  std::optional<std::string> started = StartTimeOfStat(stat_text);
  return started.has_value() ? FormatScratchOwner(pid, *started) : "";
}

bool IsOwnDirectory(const struct stat &found, uid_t user) {
  return S_ISDIR(found.st_mode) && found.st_uid == user;
}

absl::StatusOr<bool> ScratchIsStale(
    const absl::StatusOr<struct stat> &found, uid_t user,
    absl::FunctionRef<absl::StatusOr<std::string>()> owner_text,
    absl::FunctionRef<absl::StatusOr<std::string>(pid_t)> stat_text) {
  if (!found.ok()) return found.status();
  if (!IsOwnDirectory(*found, user)) return false;
  absl::StatusOr<std::string> text = owner_text();
  if (!text.ok()) return text.status();
  std::optional<ScratchOwner> owner = ParseScratchOwner(*text);
  if (!owner.has_value()) return false;
  absl::StatusOr<std::string> stat = stat_text(owner->pid);
  if (absl::IsNotFound(stat.status())) return true;
  if (!stat.ok()) return stat.status();
  std::optional<std::string> started = StartTimeOfStat(*stat);
  return started.has_value() && *started != owner->started;
}

std::vector<std::string> PassedTargets(std::string_view output) {
  std::vector<std::string> passed;
  for (std::string_view line : Lines(output)) {
    std::string_view label = LabelOf(line);
    if (label.empty()) continue;
    std::string_view rest = line.substr(label.size());
    // `(cached) PASSED` and `(3/4 cached) PASSED` are passes too.
    if (absl::StrContains(rest, " PASSED")) passed.emplace_back(label);
  }
  return passed;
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

namespace {

// How many target labels of a kind are named: chosen, enough to find the run.
constexpr size_t kNamedLabels = 3;

// The actions of one kind of remote failure: how many, and the first labels.
struct Kind {
  int count = 0;
  std::vector<std::string> labels;
};

// The first Bazel label of `line`, cut at the first character a label has no
// (so no header or key value that follows it is taken); empty if none.
std::string FirstLabel(std::string_view line) {
  for (std::string_view word : absl::StrSplit(line, ' ')) {
    if (!absl::StartsWith(word, "//")) continue;
    size_t end = 0;
    while (end < word.size() &&
           (absl::ascii_isalnum(static_cast<unsigned char>(word[end])) ||
            absl::StrContains("/:_.+-", word[end]))) {
      ++end;
    }
    return std::string(word.substr(0, end));
  }
  return "";
}

void Add(Kind &kind, const std::string &label) {
  ++kind.count;
  if (!label.empty() && kind.labels.size() < kNamedLabels) {
    kind.labels.push_back(label);
  }
}

// Whether `line` starts a Bazel line of its own, ending an error block (an
// `ERROR:` line starts the next block: ErrorBlocks).
bool EndsBlock(std::string_view line) {
  return absl::StartsWith(line, "INFO: ") ||
         absl::StartsWith(line, "WARNING: ") || absl::StartsWith(line, "//") ||
         absl::StartsWith(line, "Executed ");
}

std::string Plural(int count, std::string_view one) {
  return absl::StrCat(count, " ", one, count == 1 ? "" : "s");
}

std::string Described(const Kind &kind) {
  return kind.labels.empty()
             ? ""
             : absl::StrCat(", e.g. ", absl::StrJoin(kind.labels, ", "));
}

// The error blocks of `output`: an `ERROR:` line with the lines after it up
// to the next line of Bazel's own.
std::vector<std::string> ErrorBlocks(std::string_view output) {
  std::vector<std::string> blocks;
  bool open = false;
  for (std::string_view line : Lines(output)) {
    bool starts = absl::StartsWith(line, "ERROR: ");
    if (starts) blocks.emplace_back();
    open = starts || (open && !EndsBlock(line));
    if (open) absl::StrAppend(&blocks.back(), line, "\n");
  }
  return blocks;
}

// Whether `block` says a stream of execution updates was lost.
bool LostStream(std::string_view block) {
  constexpr auto kMarkers = std::to_array<std::string_view>(
      {"receive execution update", "create pubsub channel"});
  return absl::c_any_of(kMarkers, [&](std::string_view text) {
    return absl::StrContains(block, text);
  });
}

}  // namespace

std::string RemoteFailureKinds(std::string_view output) {
  Kind refused;
  Kind lost;
  Kind other;
  for (const std::string &block : ErrorBlocks(output)) {
    std::string label = FirstLabel(block.substr(0, block.find('\n')));
    if (absl::StrContains(block, "UNAUTHENTICATED")) {
      Add(refused, label);
    } else if (LostStream(block)) {
      Add(lost, label);
    } else if (absl::StrContains(block, "Remote Execution Failure") ||
               absl::StrContains(block.substr(0, block.find('\n')),
                                 "(Exit 34)")) {
      Add(other, label);
    }
  }
  std::vector<std::string> clauses;
  if (refused.count > 0) {
    clauses.push_back(absl::StrCat(
        "the remote service refused ", Plural(refused.count, "action"),
        " as UNAUTHENTICATED", Described(refused),
        "; nothing to rerun until it accepts again"));
  }
  if (lost.count > 0) {
    clauses.push_back(absl::StrCat(
        "lost ", Plural(lost.count, "execution-update stream"),
        "; a rerun reads any that finished from the cache and runs the rest",
        Described(lost).empty()
            ? ""
            : absl::StrCat(" (", Described(lost).substr(2), ")")));
  }
  if (other.count > 0) {
    clauses.push_back(absl::StrCat(
        Plural(other.count, "remote execution failure"), Described(other)));
  }
  return absl::StrJoin(clauses, "; ");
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
    std::string line = LineWithoutColour(raw);
    if (IsFailureLine(line) && !absl::c_linear_search(found, line)) {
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

namespace {

// A test configured in the events: its size and tags, which the filters of
// the command read.
struct ListedTest {
  std::string size;  // lower case, as `test_size_filters` names it
  std::vector<std::string> tags;
};

// What the events read so far hold.
struct EventsRead {
  absl::btree_map<std::string, ListedTest> tests;
  absl::btree_set<std::string> skipped;
  bool finished = false;
  // The event that Bazel marks `lastMessage`, which says the stream is whole.
  bool last = false;
  // The canonical command line was read, with the value of each filter
  // option in it (the last of its occurrences).
  bool command_line = false;
  absl::btree_map<std::string, std::string> filters;
};

// The options of a command line that filter the tests.
constexpr std::string_view kFilterOptions[] = {
    "test_size_filters", "test_tag_filters", "test_lang_filters",
    "test_timeout_filters"};

// Whether `event` is marked `lastMessage` (the stream's own marker that
// nothing follows).
bool IsLastMessage(const simdjson::dom::object &event) {
  bool last = false;
  return event["lastMessage"].get(last) == simdjson::SUCCESS && last;
}

// Notes the option `element` if it names a filter of tests.
void ReadFilterOption(const simdjson::dom::element &element, EventsRead &read) {
  simdjson::dom::object option;
  std::string_view name;
  std::string_view value;
  if (element.get(option) == simdjson::SUCCESS &&
      option["optionName"].get(name) == simdjson::SUCCESS &&
      option["optionValue"].get(value) == simdjson::SUCCESS &&
      absl::c_linear_search(kFilterOptions, name)) {
    read.filters[std::string(name)] = std::string(value);
  }
}

// Reads the filters of the canonical command line of the stream: the options
// of its `command options` section named as filters of tests.
void ReadCommandLine(const simdjson::dom::object &line, EventsRead &read) {
  std::string_view label;
  simdjson::dom::array sections;
  if (line["commandLineLabel"].get(label) != simdjson::SUCCESS ||
      label != "canonical" ||
      line["sections"].get(sections) != simdjson::SUCCESS) {
    return;
  }
  read.command_line = true;
  for (simdjson::dom::element element : sections) {
    simdjson::dom::object section;
    std::string_view name;
    simdjson::dom::array options;
    if (element.get(section) != simdjson::SUCCESS ||
        section["sectionLabel"].get(name) != simdjson::SUCCESS ||
        name != "command options" ||
        section["optionList"]["option"].get(options) != simdjson::SUCCESS) {
      continue;
    }
    for (simdjson::dom::element option : options) {
      ReadFilterOption(option, read);
    }
  }
}

// A target configured with a test size: the test, with its size and tags.
void ReadConfigured(const simdjson::dom::object &body, std::string_view label,
                    EventsRead &read) {
  std::string_view size;
  if (body["testSize"].get(size) != simdjson::SUCCESS) return;
  ListedTest &test = read.tests[std::string(label)];
  test.size = absl::AsciiStrToLower(size);
  simdjson::dom::array tags;
  if (body["tag"].get(tags) != simdjson::SUCCESS) return;
  for (simdjson::dom::element element : tags) {
    std::string_view tag;
    if (element.get(tag) == simdjson::SUCCESS) test.tags.emplace_back(tag);
  }
}

// Reads one event: a target configured with a test size, a target skipped,
// the end of the build, the command line.
absl::Status ReadEvent(simdjson::dom::parser &parser, std::string_view line,
                       size_t line_number, EventsRead &read) {
  simdjson::dom::object event;
  simdjson::dom::object id;
  if (parser.parse(line.data(), line.size()).get(event) != simdjson::SUCCESS ||
      event["id"].get(id) != simdjson::SUCCESS || id.begin() == id.end()) {
    return absl::InvalidArgumentError(
        absl::StrCat("line ", line_number, " of the build events is no event"));
  }
  std::string_view kind = (*id.begin()).key;
  std::string_view label;
  static_cast<void>((*id.begin()).value.at_key("label").get(label));
  simdjson::dom::object body;
  if (kind == "buildFinished") read.finished = true;
  if (IsLastMessage(event)) read.last = true;
  if (kind == "targetConfigured" &&
      event["configured"].get(body) == simdjson::SUCCESS) {
    ReadConfigured(body, label, read);
  }
  if (kind == "structuredCommandLine" &&
      event["structuredCommandLine"].get(body) == simdjson::SUCCESS) {
    ReadCommandLine(body, read);
  }
  std::string_view reason;
  if (kind == "targetCompleted" &&
      event["aborted"].get(body) == simdjson::SUCCESS &&
      body["reason"].get(reason) == simdjson::SUCCESS && reason == "SKIPPED") {
    read.skipped.emplace(label);
  }
  return absl::OkStatus();
}

// The events read whole: an error unless the stream is whole and configured a
// test; the skipped tests are out of `tests`.
absl::StatusOr<EventsRead> ReadEvents(std::string_view events) {
  EventsRead read;
  simdjson::dom::parser parser;
  size_t line_number = 0;
  for (std::string_view line : absl::StrSplit(events, '\n')) {
    ++line_number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty()) continue;
    absl::Status status = ReadEvent(parser, line, line_number, read);
    if (!status.ok()) return status;
  }
  if (!read.finished || !read.last) {
    return absl::InvalidArgumentError(
        "the build events end with no buildFinished event or no event marked "
        "lastMessage: Bazel did not finish writing them");
  }
  // A build that configured no test is no listing of tests; one whose tests
  // were all skipped is an empty set.
  if (read.tests.empty()) {
    return absl::InvalidArgumentError("the build events list no test");
  }
  for (const std::string &label : read.skipped) read.tests.erase(label);
  return read;
}

// Whether the tags of a test pass `test_tag_filters`, as Bazel's tagFilter
// (TargetUtils) decides it with sortTagsBySense (TestTargetUtils) at 9.2.0: a
// `-tag` is excluded, a `+tag` is required (the `+` is syntax), and so is a
// bare `tag` but `manual`, which is no filter; a test passes if it has none of
// the excluded tags and, when any is required, at least one of them.
bool PassesTagFilter(std::string_view filter,
                     const std::vector<std::string> &tags) {
  if (filter.empty()) return true;
  bool any_required = false;
  bool has_required = false;
  // The entries are kept as Bazel's comma-separated list keeps them, the
  // empty ones too: `,-slow` requires the tag "".
  for (std::string_view entry : absl::StrSplit(filter, ',')) {
    bool excluded = absl::ConsumePrefix(&entry, "-");
    bool plus = !excluded && absl::ConsumePrefix(&entry, "+");
    if (!excluded && !plus && entry == "manual") continue;
    bool present = absl::c_linear_search(tags, entry);
    if (excluded && present) return false;
    if (!excluded) {
      any_required = true;
      has_required = has_required || present;
    }
  }
  return !any_required || has_required;
}

// Whether `test_tag_filters` names a value that Bazel's tag filter finds among
// the tags of a test rule (Rule.getRuleTags adds the values of its size,
// timeout, flaky and local attributes), which the events do not list: the first
// such entry as written, or none.
std::string_view AttributeTag(std::string_view filter) {
  constexpr std::string_view kAttributes[] = {
      "small", "medium",  "large", "enormous", "short", "moderate",
      "long",  "eternal", "flaky", "noflaky",  "local", "nolocal"};
  for (std::string_view entry : absl::StrSplit(filter, ',')) {
    std::string_view value = entry;
    if (!absl::ConsumePrefix(&value, "-")) absl::ConsumePrefix(&value, "+");
    if (absl::c_linear_search(kAttributes, value)) return entry;
  }
  return "";
}

// The sizes `test_size_filters` lets through, as Bazel's
// TestSizeFilterConverter (an EnumFilterConverter, lib/packages, at 9.2.0)
// reads it: names without regard to case, `-size` excluded, only exclusions
// meaning every other size; an empty value is no filter (an empty set), and an
// unknown name, an empty entry or a list that leaves no size is an error of
// the command.
absl::StatusOr<absl::btree_set<std::string>> SizesOf(std::string_view filter) {
  absl::btree_set<std::string> sizes;
  if (filter.empty()) return sizes;
  constexpr std::string_view kSizes[] = {"small", "medium", "large",
                                         "enormous"};
  absl::btree_set<std::string> excluded;
  for (std::string_view entry : absl::StrSplit(filter, ',')) {
    bool minus = absl::ConsumePrefix(&entry, "-");
    std::string size = absl::AsciiStrToLower(entry);
    if (!absl::c_linear_search(kSizes, size)) {
      return absl::InvalidArgumentError(
          absl::StrCat("the test size filter '", filter, "' names no size"));
    }
    (minus ? excluded : sizes).insert(size);
  }
  if (sizes.empty()) sizes.insert(std::begin(kSizes), std::end(kSizes));
  for (const std::string &size : excluded) sizes.erase(size);
  if (sizes.empty()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "the test size filter '", filter, "' cannot match any test"));
  }
  return sizes;
}

// The value of the filter option `name`, empty if it has none.
std::string_view FilterOf(const EventsRead &read, std::string_view name) {
  auto found = read.filters.find(name);
  return found == read.filters.end() ? std::string_view() : found->second;
}

}  // namespace

absl::StatusOr<absl::btree_set<std::string>> TestsInEvents(
    std::string_view events) {
  absl::StatusOr<EventsRead> read = ReadEvents(events);
  if (!read.ok()) return read.status();
  absl::btree_set<std::string> tests;
  for (const auto &[label, test] : read->tests) tests.insert(label);
  return tests;
}

absl::StatusOr<absl::btree_set<std::string>> TestsRunInEvents(
    std::string_view events) {
  absl::StatusOr<EventsRead> read = ReadEvents(events);
  if (!read.ok()) return read.status();
  if (!read->command_line) {
    return absl::InvalidArgumentError(
        "the build events have no canonical command line, so the filters of "
        "the tests are not known");
  }
  for (std::string_view name : {"test_lang_filters", "test_timeout_filters"}) {
    if (!FilterOf(*read, name).empty()) {
      return absl::InvalidArgumentError(
          absl::StrCat(name,
                       " is set: the gate does not judge which tests it "
                       "leaves out"));
    }
  }
  std::string_view attribute =
      AttributeTag(FilterOf(*read, "test_tag_filters"));
  if (!attribute.empty()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "test_tag_filters names '", attribute,
        "', a value of a test's attributes that the events do not list: the "
        "gate does not judge which tests it leaves out"));
  }
  absl::StatusOr<absl::btree_set<std::string>> sizes =
      SizesOf(FilterOf(*read, "test_size_filters"));
  if (!sizes.ok()) return sizes.status();
  absl::btree_set<std::string> run;
  for (const auto &[label, test] : read->tests) {
    if ((sizes->empty() || sizes->contains(test.size)) &&
        PassesTagFilter(FilterOf(*read, "test_tag_filters"), test.tags)) {
      run.insert(label);
    }
  }
  return run;
}

std::vector<std::string> LostTests(const absl::btree_set<std::string> &base,
                                   const absl::btree_set<std::string> &tip) {
  std::vector<std::string> lost;
  for (const std::string &label : base) {
    if (!tip.contains(label)) lost.push_back(label);
  }
  return lost;
}

namespace {

// Whether `word` is a label: `//pkg:name`, one colon, a name after it.
bool IsLabel(std::string_view word) {
  if (!absl::StartsWith(word, "//")) return false;
  size_t colon = word.find(':');
  return colon != std::string_view::npos && colon + 1 < word.size() &&
         word.find(':', colon + 1) == std::string_view::npos &&
         word.find_first_of(", \t") == std::string_view::npos;
}

// How each reason that waives a lost test begins (WaiverProblem).
constexpr auto kWaiverForms = std::to_array<std::string_view>(
    {"moved to ", "subsumed by ", "subject deleted: ", "russ "});

// The digits of a date: year, month, day.
constexpr std::array<size_t, 3> kDateWidths = {4, 2, 2};

// Whether `date` is YYYY-MM-DD and a day of the calendar.
bool IsRealDate(std::string_view date) {
  std::vector<std::string_view> parts = absl::StrSplit(date, '-');
  if (parts.size() != kDateWidths.size()) return false;
  std::array<int, kDateWidths.size()> numbers = {};
  for (size_t n = 0; n < parts.size(); ++n) {
    if (parts[n].size() != kDateWidths[n]) return false;
    for (char c : parts[n]) {
      if (!absl::ascii_isdigit(static_cast<unsigned char>(c))) return false;
      constexpr int kBase = 10;
      numbers.at(n) = (numbers.at(n) * kBase) + (c - '0');
    }
  }
  // CivilDay normalizes a date that is none (the 30th of February), into
  // another month.
  absl::CivilDay day(numbers.at(0), numbers.at(1), numbers.at(2));
  return day.year() == numbers.at(0) && day.month() == numbers.at(1);
}

// The word that starts `rest`, without the comma that ends it, and whether
// what follows it is allowed: nothing, or `, WHY` (the comma is the word's).
struct Named {
  std::string_view word;
  bool well_formed = false;
};
Named NamedWord(std::string_view rest) {
  rest = absl::StripAsciiWhitespace(rest);
  size_t end = rest.find_first_of(" \t");
  std::string_view word = rest.substr(0, end);
  bool more = end != std::string_view::npos;
  bool comma = absl::ConsumeSuffix(&word, ",");
  return {.word = word,
          .well_formed =
              !word.empty() && (comma || !more) && !absl::EndsWith(word, ".")};
}

}  // namespace

std::optional<ParsedWeakens> ParseWeakensEntry(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  ParsedWeakens parsed;
  size_t at = 0;
  bool ended = false;
  for (; at < words.size() && !ended; ++at) {
    std::string_view word = words[at];
    if (!absl::StartsWith(word, "//")) return std::nullopt;
    bool before_a_label =
        at + 1 < words.size() && absl::StartsWith(words[at + 1], "//");
    ended = absl::ConsumeSuffix(&word, ":");
    // A label ends with the colon, or goes on with a comma or a label next.
    if (!ended && !absl::ConsumeSuffix(&word, ",") && !before_a_label) {
      return std::nullopt;
    }
    if (!IsLabel(word)) return std::nullopt;
    parsed.labels.emplace_back(word);
  }
  if (!ended || at >= words.size()) return std::nullopt;
  parsed.reason = absl::StrJoin(words.begin() + static_cast<std::ptrdiff_t>(at),
                                words.end(), " ");
  return parsed;
}

namespace {

// A problem of how `moved to` or `subsumed by` is written.
std::string MovedFormProblem(std::string_view form, std::string_view rest) {
  Named x = NamedWord(rest);
  if (x.well_formed && IsLabel(x.word)) return "";
  return absl::StrCat("`", form,
                      "` takes one label of a test, then `, WHY` or nothing, "
                      "not even a full stop");
}

// A problem of `moved to` or `subsumed by`: its test is in TIP's run set.
std::string MovedProblem(std::string_view form, std::string_view rest,
                         const WaiverFacts &facts) {
  std::string written = MovedFormProblem(form, rest);
  if (!written.empty()) return written;
  Named x = NamedWord(rest);
  if (!facts.tip_run.contains(x.word)) {
    return absl::StrCat(x.word,
                        " is not in the run set at TIP (a test of the tree "
                        "that no gate runs, or none)");
  }
  return "";
}

// A problem of how `subject deleted:` is written, or of a path that is a test
// by its name alone.
std::string DeletedFormProblem(std::string_view rest) {
  Named path = NamedWord(rest);
  if (!path.well_formed) {
    return "`subject deleted: ` takes one path, then `, WHY` or nothing, not "
           "even a full stop";
  }
  if (IsTestFile(path.word)) {
    return absl::StrCat(path.word, " is the test, not what it tests");
  }
  return "";
}

// A problem of `subject deleted:`: its path was at BASE and is not at TIP, and
// is no part of the test.
std::string DeletedProblem(std::string_view rest, std::string_view label,
                           const WaiverFacts &facts) {
  std::string written = DeletedFormProblem(rest);
  if (!written.empty()) return written;
  Named path = NamedWord(rest);
  if (!facts.exists_at_base(path.word)) {
    return absl::StrCat(path.word, " does not exist at BASE");
  }
  if (facts.exists_at_tip(path.word)) {
    return absl::StrCat(path.word, " still exists at TIP");
  }
  absl::StatusOr<std::vector<std::string>> own = facts.own_sources(label);
  if (!own.ok()) {
    return absl::StrCat("cannot read the files ", label, " names at BASE (",
                        own.status().ToString(), ")");
  }
  if (absl::c_linear_search(*own, path.word)) {
    return absl::StrCat(path.word, " is the test, not what it tests (a file ",
                        label, " names at BASE)");
  }
  return "";
}

// A problem of `russ DATE: "WORDS"`: a real date, not after `date`, and words.
std::string RussProblem(std::string_view rest, std::string_view date) {
  size_t colon = rest.find(": ");
  std::string_view when =
      rest.substr(0, colon == std::string_view::npos ? 0 : colon);
  if (!IsRealDate(when)) {
    return "`russ ` takes a real date YYYY-MM-DD and a colon";
  }
  if (when > date) {
    return absl::StrCat("the date ", when, " is after the commit's, ", date);
  }
  std::string_view words = rest.substr(colon + 2);
  if (words.size() < 2 || words.front() != '"' || words.back() != '"') {
    return "russ's words go in double quotes after the date";
  }
  if (absl::StripAsciiWhitespace(words.substr(1, words.size() - 2)).empty()) {
    return "russ's words are empty";
  }
  return "";
}

// What the words of `reason` alone show to be wrong with it as a waiver: empty
// when nothing is, nothing when they are not surely a waiver's.
std::optional<std::string> WaiverFormProblem(std::string_view reason,
                                             std::string_view date) {
  for (std::string_view form : {"moved to ", "subsumed by "}) {
    std::string_view rest = reason;
    if (!absl::ConsumePrefix(&rest, form)) continue;
    if (!absl::StartsWith(rest, "//")) return std::nullopt;
    return MovedFormProblem(form, rest);
  }
  std::string_view rest = reason;
  if (absl::ConsumePrefix(&rest, "subject deleted: ")) {
    return DeletedFormProblem(rest);
  }
  // A year, so no prose about what russ said.
  if (absl::StartsWith(rest, "russ 2")) {
    absl::ConsumePrefix(&rest, "russ ");
    return RussProblem(rest, date);
  }
  return std::nullopt;
}

}  // namespace

bool MisplacedWaiver(std::string_view text) {
  if (ParseWeakensEntry(text).has_value()) return false;
  std::vector<std::string_view> words =
      absl::StrSplit(text, ' ', absl::SkipEmpty());
  for (size_t at = 0; at < words.size(); ++at) {
    std::string_view word = words[at];
    if (!absl::ConsumeSuffix(&word, ":") || !IsLabel(word)) continue;
    std::string reason = absl::StrJoin(
        words.begin() + static_cast<std::ptrdiff_t>(at) + 1, words.end(), " ");
    if (absl::c_any_of(kWaiverForms, [&reason](std::string_view form) {
          return absl::StartsWith(reason, form);
        })) {
      return true;
    }
  }
  return false;
}

std::string WaiverProblem(std::string_view reason, std::string_view label,
                          std::string_view date, const WaiverFacts &facts) {
  for (std::string_view form : {"moved to ", "subsumed by "}) {
    std::string_view rest = reason;
    if (absl::ConsumePrefix(&rest, form)) {
      return MovedProblem(form, rest, facts);
    }
  }
  std::string_view rest = reason;
  if (absl::ConsumePrefix(&rest, "subject deleted: ")) {
    return DeletedProblem(rest, label, facts);
  }
  if (absl::ConsumePrefix(&rest, "russ ")) return RussProblem(rest, date);
  return "the reason is none of the three forms";
}

std::vector<UnusableWaiver> UnusableWaivers(
    const std::vector<WeakensEntry> &entries) {
  std::vector<std::pair<UnusableWaiver, std::vector<std::string>>> wrong;
  absl::btree_set<std::string> soundly_named;
  for (size_t n = 0; n < entries.size(); ++n) {
    std::optional<ParsedWeakens> parsed = ParseWeakensEntry(entries[n].text);
    if (!parsed.has_value()) continue;
    std::optional<std::string> problem =
        WaiverFormProblem(parsed->reason, entries[n].date);
    if (!problem.has_value()) continue;
    if (problem->empty()) {
      soundly_named.insert(parsed->labels.begin(), parsed->labels.end());
    } else {
      wrong.emplace_back(UnusableWaiver{.entry = n, .problem = *problem},
                         parsed->labels);
    }
  }
  std::vector<UnusableWaiver> unusable;
  for (const auto &[waiver, labels] : wrong) {
    if (!absl::c_all_of(labels, [&](const std::string &label) {
          return soundly_named.contains(label);
        })) {
      unusable.push_back(waiver);
    }
  }
  return unusable;
}

WaiverJudgement JudgeLostTest(std::string_view label,
                              const std::vector<WeakensEntry> &entries,
                              const WaiverFacts &facts) {
  WaiverJudgement judged;
  for (size_t n = 0; n < entries.size(); ++n) {
    std::optional<ParsedWeakens> parsed = ParseWeakensEntry(entries[n].text);
    if (!parsed.has_value()) {
      if (NamesLabel(entries[n].text, label)) {
        judged.problems.push_back(
            absl::StrCat("`Weakens: ", entries[n].text,
                         "` names it but is not `LABEL[, LABEL...]: REASON`"));
      }
      continue;
    }
    if (!absl::c_linear_search(parsed->labels, label)) continue;
    std::string problem =
        WaiverProblem(parsed->reason, label, entries[n].date, facts);
    if (problem.empty()) {
      judged.waived_by = n;
      judged.problems.clear();
      return judged;
    }
    judged.problems.push_back(
        absl::StrCat("`Weakens: ", entries[n].text, "`: ", problem));
  }
  return judged;
}

std::string WaiverGrammar() {
  return "a `Weakens:` entry in the final paragraph of a commit of the range "
         "waives it, naming its label and giving ONE reason: "
         "`Weakens: //a:t: moved to //x:t[, WHY]` or `subsumed by //x:t[, "
         "WHY]` (//x:t is in the run set at TIP); `Weakens: //a:t: subject "
         "deleted: PATH[, WHY]` (PATH exists at BASE and not at TIP, and is "
         "no test: not what the lost test itself names); "
         "`Weakens: //a:t: russ YYYY-MM-DD: \"his words\"` (a real date, not "
         "after the commit's; the third means asking russ first, by way of "
         "Integration). Several labels with one reason: the labels one to a "
         "continuation line, each but the last ended by a comma, the reason "
         "once at the end after the last label's colon. Night-only, `manual`, "
         "incompatible and filtered all count as no longer run";
}

std::string FormatWaiverRefusal(const std::vector<std::string> &unwaived,
                                const std::vector<std::string> &problems) {
  std::string why =
      problems.empty()
          ? ""
          : absl::StrCat("\nwhy:\n  ", absl::StrJoin(problems, "\n  "));
  return absl::StrCat(FormatLostTests(unwaived), why,
                      "; fix: keep it running, or ", WaiverGrammar());
}

std::optional<std::vector<std::string>> ScriptEnvironment(
    std::string_view script) {
  constexpr std::string_view kStart = "  exec env \\\n";
  constexpr std::string_view kIndent = "    ";
  constexpr std::string_view kEnd = " \\";
  size_t at = script.find(kStart);
  if (at == std::string_view::npos) return std::nullopt;
  std::vector<std::string> words;
  for (std::string_view line :
       absl::StrSplit(script.substr(at + kStart.size()), '\n')) {
    // The program comes next, with less of an indent.
    if (!absl::ConsumePrefix(&line, kIndent)) return words;
    if (!absl::ConsumeSuffix(&line, kEnd) ||
        line.find_first_of("'\"\\$`") != std::string_view::npos) {
      return std::nullopt;
    }
    if (absl::ConsumePrefix(&line, "-u ")) words.emplace_back("-u");
    words.emplace_back(line);
  }
  return std::nullopt;
}

std::string FormatLostTests(const std::vector<std::string> &lost) {
  return absl::StrCat(lost.size(),
                      lost.size() == 1
                          ? " test the gate runs at BASE no longer runs"
                          : " tests the gate runs at BASE no longer run",
                      " at TIP:\n  ", absl::StrJoin(lost, "\n  "));
}

std::optional<std::string> OutputBaseOfLink(std::string_view target) {
  // The last one: the output base may itself be inside another's execroot.
  size_t at = target.rfind("/execroot/");
  if (at == std::string_view::npos || at == 0) return std::nullopt;
  return std::string(target.substr(0, at));
}

std::vector<std::string> TransientScopeArguments(std::string_view name,
                                                 std::span<const pid_t> pids,
                                                 int cpu_weight,
                                                 std::string_view slice) {
  // How long busctl waits for the reply: the call returns before the move is
  // done, and a user manager that does not answer must not hold the gate.
  std::vector<std::string> arguments = {"--user",
                                        "--quiet",
                                        "--timeout=10",
                                        "call",
                                        "org.freedesktop.systemd1",
                                        "/org/freedesktop/systemd1",
                                        "org.freedesktop.systemd1.Manager",
                                        "StartTransientUnit",
                                        "ssa(sv)a(sa(sv))",
                                        std::string(name),
                                        "fail",
                                        slice.empty() ? "2" : "3",
                                        "PIDs",
                                        "au",
                                        absl::StrCat(pids.size())};
  for (pid_t pid : pids) arguments.push_back(absl::StrCat(pid));
  for (const std::string &word :
       {std::string("CPUWeight"), std::string("t"), absl::StrCat(cpu_weight)}) {
    arguments.push_back(word);
  }
  if (!slice.empty()) {
    for (std::string_view word :
         {std::string_view("Slice"), std::string_view("s"), slice}) {
      arguments.emplace_back(word);
    }
  }
  arguments.emplace_back("0");
  return arguments;
}

namespace {
constexpr std::string_view kKeptHeader = "dcfs-history-gate-list 1";
constexpr std::string_view kKeptEnd = "end";

void AppendPart(std::string *absl_nonnull out, std::string_view name,
                const std::vector<std::string> &lines) {
  absl::StrAppend(out, name, " ", lines.size(), "\n");
  for (const std::string &line : lines) {
    absl::StrAppend(out, absl::StrReplaceAll(line, {{"\n", " "}}), "\n");
  }
}

// The `count` lines after the line `name COUNT` at `*at`, or nothing.
std::optional<std::vector<std::string>> TakePart(
    const std::vector<std::string_view> &lines, size_t *absl_nonnull at,
    std::string_view name) {
  if (*at >= lines.size()) return std::nullopt;
  std::string_view head = lines[*at];
  if (!absl::ConsumePrefix(&head, absl::StrCat(name, " "))) return std::nullopt;
  size_t count = 0;
  if (!absl::SimpleAtoi(head, &count)) return std::nullopt;
  ++*at;
  if (count > lines.size() - *at) return std::nullopt;
  std::vector<std::string> part;
  part.reserve(count);
  for (size_t n = 0; n < count; ++n) part.emplace_back(lines[(*at)++]);
  return part;
}
}  // namespace

std::string FormatKeptList(const std::vector<std::string> &key,
                           const std::vector<std::string> &roots,
                           const absl::btree_set<std::string> &tests) {
  std::string out = absl::StrCat(kKeptHeader, "\n");
  AppendPart(&out, "key", key);
  AppendPart(&out, "roots", roots);
  AppendPart(&out, "tests",
             std::vector<std::string>(tests.begin(), tests.end()));
  absl::StrAppend(&out, kKeptEnd, "\n");
  return out;
}

std::optional<ParsedKept> ParseKeptListAnyKey(std::string_view text) {
  if (text.empty() || text.back() != '\n') return std::nullopt;
  text.remove_suffix(1);
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  size_t at = 0;
  if (lines[at++] != kKeptHeader) return std::nullopt;
  std::optional<std::vector<std::string>> key = TakePart(lines, &at, "key");
  std::optional<std::vector<std::string>> roots = TakePart(lines, &at, "roots");
  std::optional<std::vector<std::string>> tests = TakePart(lines, &at, "tests");
  if (!key.has_value() || !roots.has_value() || !tests.has_value() ||
      tests->empty()) {
    return std::nullopt;
  }
  if (at + 1 != lines.size() || lines[at] != kKeptEnd) return std::nullopt;
  ParsedKept parsed;
  parsed.key = *std::move(key);
  parsed.list.roots = *std::move(roots);
  parsed.list.tests.insert(tests->begin(), tests->end());
  return parsed;
}

std::optional<KeptList> ParseKeptList(std::string_view text,
                                      const std::vector<std::string> &key) {
  std::optional<ParsedKept> parsed = ParseKeptListAnyKey(text);
  if (!parsed.has_value() || parsed->key != key) return std::nullopt;
  return std::move(parsed->list);
}

std::vector<std::string> ListsToPrune(
    std::vector<std::pair<std::string, int64_t>> lists, size_t keep) {
  // Newest first; the same second goes by name, so that the choice is fixed.
  std::ranges::sort(lists, [](const auto &a, const auto &b) {
    return a.second != b.second ? a.second > b.second : a.first > b.first;
  });
  std::vector<std::string> prune;
  for (size_t n = keep; n < lists.size(); ++n) prune.push_back(lists[n].first);
  std::ranges::sort(prune);
  return prune;
}

bool IsVariantSource(std::string_view path) {
  if (!absl::StartsWith(path, "test/") &&
      !absl::StartsWith(path, "bedrock/testonly/") &&
      !absl::StartsWith(path, "dcfs/testonly/") &&
      !absl::StartsWith(path, "fusewire/testonly/")) {
    return false;
  }
  std::string_view name = path.substr(path.rfind('/') + 1);
  return name != "BUILD" && name != "BUILD.bazel" &&
         !absl::EndsWith(name, ".bzl") && !absl::EndsWith(name, ".md");
}

DependencyGraph ParseDependencyGraph(std::string_view text) {
  // A node is `  "A"` and an edge `  "A" -> "B"`: splitting on the quotes puts
  // the labels at the odd places.
  constexpr size_t kNodeParts = 3;
  constexpr size_t kEdgeParts = 5;
  constexpr size_t kFrom = 1;
  constexpr size_t kTo = 3;
  DependencyGraph graph;
  for (std::string_view line : Lines(text)) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.starts_with('"')) continue;
    std::vector<std::string_view> quoted = absl::StrSplit(line, '"');
    if (quoted.size() < kNodeParts) continue;
    absl::btree_set<std::string> &edges = graph[std::string(quoted[kFrom])];
    if (quoted.size() >= kEdgeParts && quoted[kFrom + 1] == " -> ") {
      edges.emplace(quoted[kTo]);
      graph[std::string(quoted[kTo])];
    }
  }
  return graph;
}

namespace {

// Whether a rule with these dependencies is an archive of guest scripts.
bool IsArchive(const absl::btree_set<std::string> &edges) {
  return edges.contains(kArchiveTool);
}

// For each label, the labels that depend on it. The archives of guest scripts
// are the rules with an edge to their tool. Each takes every script of
// test/qemu/guest as an input, so that by plain reverse dependencies one
// changed script would reach every guest test; a shell test has an edge of its
// own to its script, and the edges from an archive to a .sh file are not
// followed. Recognised by the tool and not by the name, which a rename would
// lose; if the tool is renamed, no edge is skipped and a script reaches every
// variant, so that it falls over the limit and is printed.
absl::btree_map<std::string, std::vector<std::string_view>> Dependents(
    const DependencyGraph &graph) {
  absl::btree_map<std::string, std::vector<std::string_view>> dependents;
  for (const auto &[node, edges] : graph) {
    bool archive = IsArchive(edges);
    for (const std::string &edge : edges) {
      if (archive && absl::EndsWith(edge, ".sh")) continue;
      dependents[edge].push_back(node);
    }
  }
  return dependents;
}

// `start` and every label that depends on it, through `dependents`.
absl::btree_set<std::string> WithDependents(
    const absl::btree_map<std::string, std::vector<std::string_view>>
        &dependents,
    const std::string &start) {
  absl::btree_set<std::string> seen = {start};
  std::vector<std::string_view> pending = {start};
  while (!pending.empty()) {
    std::string_view node = pending.back();
    pending.pop_back();
    auto found = dependents.find(node);
    if (found == dependents.end()) continue;
    for (std::string_view above : found->second) {
      if (seen.emplace(above).second) pending.push_back(above);
    }
  }
  return seen;
}

}  // namespace

absl::btree_map<std::string, absl::btree_set<std::string>> TargetsReaching(
    const DependencyGraph &graph, const absl::btree_set<std::string> &files,
    const absl::btree_set<std::string> &targets) {
  absl::btree_map<std::string, std::vector<std::string_view>> dependents =
      Dependents(graph);
  absl::btree_map<std::string, absl::btree_set<std::string>> reach;
  for (const std::string &file : files) {
    absl::btree_set<std::string> &reached = reach[file];
    for (const std::string &node : WithDependents(dependents, file)) {
      if (targets.contains(node)) reached.insert(node);
    }
  }
  return reach;
}

VariantChoice ChooseVariants(
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_set<std::string> &variants, size_t limit) {
  VariantChoice choice;
  for (const auto &[file, reached] : reach) {
    absl::btree_set<std::string> mine;
    for (const std::string &target : reached) {
      if (variants.contains(target)) mine.insert(target);
    }
    if (mine.size() > limit) {
      choice.over[file] = mine.size();
    } else {
      choice.run.merge(mine);
    }
  }
  return choice;
}

std::vector<std::string> SourcedScripts(
    const DependencyGraph &graph,
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_set<std::string> &variants) {
  absl::btree_set<std::string> inputs;
  for (const auto &[node, edges] : graph) {
    if (!IsArchive(edges)) continue;
    for (const std::string &edge : edges) {
      if (absl::EndsWith(edge, ".sh")) inputs.insert(edge);
    }
  }
  std::vector<std::string> sourced;
  for (const auto &[file, reached] : reach) {
    if (!inputs.contains(file)) continue;
    bool named = absl::c_any_of(
        reached, [&](const std::string &t) { return variants.contains(t); });
    if (!named) sourced.push_back(file);
  }
  return sourced;
}

std::vector<std::string> MissingNodes(
    const DependencyGraph &graph,
    const absl::btree_set<std::string> &variants) {
  std::vector<std::string> missing;
  for (const std::string &variant : variants) {
    if (!graph.contains(variant)) missing.push_back(variant);
  }
  return missing;
}

std::vector<NotOnRow> ParseNotOn(std::string_view text) {
  std::vector<NotOnRow> rows;
  for (std::string_view line : Lines(text)) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string_view> parts = absl::StrSplit(line, '|');
    if (parts.size() != 2) continue;
    rows.push_back(
        NotOnRow{.label = std::string(absl::StripAsciiWhitespace(parts[0])),
                 .kernel = std::string(absl::StripAsciiWhitespace(parts[1]))});
  }
  return rows;
}

std::vector<std::pair<NotOnRow, std::string>> NotOnHits(
    const std::vector<NotOnRow> &rows,
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach,
    const absl::btree_map<std::string, size_t> &over) {
  std::vector<std::pair<NotOnRow, std::string>> hits;
  for (const NotOnRow &row : rows) {
    for (const auto &[file, reached] : reach) {
      if (!over.contains(file) && reached.contains(row.label)) {
        hits.emplace_back(row, file);
        break;
      }
    }
  }
  return hits;
}

}  // namespace dcfs
