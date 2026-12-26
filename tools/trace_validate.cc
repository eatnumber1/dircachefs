// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/trace_validate.h"

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"

// WIFEXITED, WEXITSTATUS and WTERMSIG: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/trace_names.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kName = kTraceValidateName;

// How many lines of TLC's output a failure shows: its tail, then the lines
// after each `Error:`.
// chosen: the numbers formal/trace_validate.sh printed (tail -n 40, head -n
// 20, grep -A3); they only bound what a person reads.
constexpr size_t kErrorTailLines = 40;
constexpr size_t kErrorLines = 20;
constexpr size_t kErrorContext = 3;

// How many lines of the guest's output a failed run shows.
// chosen: the 200 formal/trace_validate.sh showed (tail -n 200).
constexpr size_t kGuestTailLines = 200;

// The first event of a trace file is its begin line.
constexpr int64_t kHeaderLines = 1;

// What the recorder's lines are searched for.
constexpr std::string_view kBegin = R"("ev":"begin")";
constexpr std::string_view kCut = R"("ev":"cut")";
constexpr std::string_view kGone = R"("ev":"gone")";
constexpr std::string_view kClean = R"("ev":"clean")";
// FinishRun's checkpoint: a stop's last line when it leaves a writer's row
// and so records no clean flag (the stop makes no sync: no later line).
constexpr std::string_view kCheckpoint = R"("ev":"checkpoint")";
constexpr std::string_view kDb = R"(,"db":)";
constexpr std::string_view kDbObject = R"(,"db":{)";
constexpr std::string_view kWhy = R"("why":")";

// The prefix of an action's name in TLC's coverage and the mark before its
// counts.
constexpr std::string_view kActionPrefix = "T_";
constexpr std::string_view kCountsMark = ">: ";
// The line that begins each of TLC's coverage blocks.
constexpr std::string_view kCoverageBlock = "The coverage statistics";

std::vector<std::string_view> Lines(std::string_view text) {
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  // StrSplit gives at least one piece; the last is empty after a final newline.
  if (lines.back().empty()) lines.pop_back();
  return lines;
}

int64_t NewlineCount(std::string_view text) {
  return absl::c_count(text, '\n');
}

// The line `number` (from 1, at least 1) of `text`, "" if there is none.
std::string_view LineAt(std::string_view text, int64_t number) {
  std::vector<std::string_view> lines = Lines(text);
  if (std::cmp_greater(number, lines.size())) return "";
  return lines[static_cast<size_t>(number - 1)];
}

// A trace's name made safe for a file name, injectively (SafeTraceName, as
// the recorder names a daemon's traces).
std::string Safe(std::string_view s) { return SafeTraceName(s); }

// One recorder line, taken apart as the script's awk took it: the trace and
// the directory are its second and third fields (runs of spaces and tabs
// separate fields), and the JSON is what follows them and two single spaces,
// or the whole line if it does not have that shape.
struct Parsed {
  std::string trace;
  std::string dir;
  std::string json;
};

// `line` starts with `tag`.
Parsed Parse(std::string_view line, std::string_view tag) {
  std::vector<std::string_view> fields =
      absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  Parsed parsed;
  if (fields.size() > 1) parsed.trace = std::string(fields[1]);
  if (fields.size() > 2) parsed.dir = std::string(fields[2]);
  // sub(/^TAG [^ ]+ [^ ]+ /, "", json): the line itself if it does not match.
  std::string_view rest = line.substr(tag.size());
  parsed.json = std::string(line);
  size_t first = rest.find(' ');
  if (first == std::string_view::npos || first == 0) return parsed;
  rest.remove_prefix(first + 1);
  size_t second = rest.find(' ');
  if (second == std::string_view::npos || second == 0) return parsed;
  parsed.json = std::string(rest.substr(second + 1));
  return parsed;
}

// The "db" of a line: everything after its last `,"db":`, without a final
// `}`; the whole line if there is none (the recorder gives every begin line
// its state).
std::string DbOf(std::string_view json) {
  size_t at = json.rfind(kDb);
  std::string_view db =
      at == std::string_view::npos ? json : json.substr(at + kDb.size());
  absl::ConsumeSuffix(&db, "}");
  return std::string(db);
}

enum class Kind { kDirectory, kFile, kNodeId, kIdentity };

struct KindSpec {
  std::string_view tag;     // the line's first word and a space
  std::string_view prefix;  // the name's prefix
  std::string_view module;  // the TLC module
};

constexpr KindSpec SpecOf(Kind kind) {
  if (kind == Kind::kDirectory) {
    return {.tag = "DCFS-TRACE ", .prefix = "", .module = "Trace"};
  }
  if (kind == Kind::kFile) {
    return {.tag = "DCFS-REVAL ", .prefix = "reval/", .module = "RevalTrace"};
  }
  if (kind == Kind::kNodeId) {
    return {.tag = "DCFS-LIFE ", .prefix = "life/", .module = "LifetimeTrace"};
  }
  return {.tag = "DCFS-IDENT ", .prefix = "ident/", .module = "IdentTrace"};
}

// The recorder lines of `serial` with `tag`, without their CRs: each from
// its tag to the end of its line. The recorder writes a line, newline
// included, in one write (TraceRecorder::WriteBytes), and a tty takes one
// write whole before another's (drivers/tty/tty_io.c:iterate_tty_write, Linux
// v6.18, holds tty_write_lock over it, unless a signal cuts it short), so
// another writer of the console that writes a line in pieces (stdio's
// unbuffered stderr, as testutil waitcount's) may put its first piece before
// the tag, and its next on the line after. A line cut by a signal or by a
// kernel message is still lost or broken.
std::vector<std::string> TaggedLines(std::string_view serial,
                                     std::string_view tag) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(serial, '\n')) {
    std::string clean(line);
    std::erase(clean, '\r');
    if (size_t at = clean.find(tag); at != std::string::npos) {
      lines.push_back(clean.substr(at));
    }
  }
  return lines;
}

// What a kind's lines have in common while they are split.
struct KindState {
  absl::btree_map<std::string, std::string> file_of;  // key -> file name
  absl::btree_map<std::string, std::string> db;       // key -> latest state
  absl::btree_map<std::string, int> segments;  // key -> a file's segments
  // key -> the key of its current segment: the key itself, or (a file's
  // later segments) `<key>.<n>`.
  absl::btree_map<std::string, std::string> segment_key;
  // (key, run) of every begin line of a run seen: a second is a problem.
  absl::btree_set<std::pair<std::string, int64_t>> begun;
  // A file's name -> the key whose trace it holds.
  absl::btree_map<std::string, std::string> key_of_file;
  // A trace name (a database's) -> the highest run its lines carried.
  absl::btree_map<std::string, int64_t> highest_run;
  absl::btree_set<std::string> done;
};

// Whether `p` ends its trace: a cut or gone line of a directory's, a cut line
// of a file's. Notes the end, and the events its trace had before it.
bool EndsTrace(Kind kind, const Parsed &p, const std::string &key,
               KindState *state,
               const absl::btree_map<std::string, std::string> &files,
               TraceSplit *split, KindLines *count) {
  bool cut = absl::StrContains(p.json, kCut);
  bool gone = absl::StrContains(p.json, kGone);
  bool ends = (kind == Kind::kDirectory && (cut || gone)) ||
              (kind == Kind::kFile && cut);
  if (!ends) return false;
  split->ends.emplace_back(
      absl::StrCat(SpecOf(kind).prefix, state->segment_key.at(key)), p.json);
  split->end_events.push_back(NewlineCount(files.at(state->file_of.at(key))) -
                              kHeaderLines);
  ++(cut ? count->cuts : count->gone);
  state->done.insert(key);
  return true;
}

// The line of a directory's trace with its state: the recorder leaves out a
// state that equals the previous line's.
std::string WithDb(std::string_view json, const std::string &key,
                   KindState *state) {
  if (absl::StrContains(json, kDbObject)) {
    state->db[key] = DbOf(json);
    return std::string(json);
  }
  return absl::StrCat(json.substr(0, json.size() - 1), kDb, state->db[key],
                      "}");
}

// The number `text` starts with, its digits run together (TLC may group
// them with commas); nullopt if it does not start with a digit.
std::optional<int64_t> LeadingNumber(std::string_view text) {
  std::string digits;
  for (char c : text) {
    if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
      digits.push_back(c);
    } else if (c != ',' || digits.empty()) {
      break;
    }
  }
  int64_t value = 0;
  if (digits.empty() || !absl::SimpleAtoi(digits, &value)) return std::nullopt;
  return value;
}

// The run number a daemon process stamped the line with (its JSON's
// "run"), or nullopt for a line with none (a test's recorder's).
std::optional<int64_t> RunOf(std::string_view json) {
  // The JSON's first field, as TraceRecorder::WriteLine puts it: "run"
  // anywhere else (a later field, inside a string) is no run.
  if (!absl::ConsumePrefix(&json, R"({"run":)")) return std::nullopt;
  return LeadingNumber(json);
}

// Starts the trace of `key` at its begin line: its first segment, or, if
// it has begun, a new segment `<key>.<n>` (a file's, in a later run:
// SplitLine); whether it did. Two keys whose files would share a name (a
// file's later segment and a trace of a directory "<id>.<n>"; the names
// are otherwise injective, Safe) is a problem of the run, and the second
// starts nothing.
bool BeginTrace(Kind kind, const Parsed &p, const std::string &key,
                KindState *state,
                absl::btree_map<std::string, std::string> *files,
                TraceSplit *split) {
  std::string segment = key;
  std::string stem = absl::StrCat(Safe(p.trace), "@", p.dir);
  int n = state->file_of.contains(key) ? state->segments[key] + 1 : 1;
  if (n > 1) {
    absl::StrAppend(&segment, ".", n);
    absl::StrAppend(&stem, ".", n);
  }
  std::string name = absl::StrCat(stem, ".jsonl");
  // A key never meets its own file name again: each segment has a new n.
  auto [owner, fresh] = state->key_of_file.emplace(name, key);
  if (!fresh) {
    split->problems.push_back(absl::StrCat(SpecOf(kind).prefix, owner->second,
                                           " and ", SpecOf(kind).prefix, key,
                                           " share the file name ", stem));
    return false;
  }
  state->segments[key] = n;
  state->done.erase(key);
  state->file_of[key] = name;
  state->segment_key[key] = segment;
  absl::StrAppend(&(*files)[name], p.json, "\n");
  if (kind == Kind::kDirectory) state->db[key] = DbOf(p.json);
  return true;
}

// A begin line of a trace that has begun. The recorder begins a trace once
// per daemon process (its dirs_, files_, lives_ and idents_ only grow), so a
// second within any one run is a broken promise, a problem of the run. One
// of a later run is that process's first look: a file's trace starts again
// (reval.tla's Init holds at a begin: no shared fd; a crash or a stop
// reval.tla has no step for came between, and what came before is a prefix
// of a behavior, checked as one); a directory's or nodeid's goes on (the
// later process's run lines carry it across). One with no run (a test's one
// recorder) is dropped.
void BeginAgain(Kind kind, const Parsed &p, const std::string &key,
                std::optional<int64_t> run, KindState *state,
                absl::btree_map<std::string, std::string> *files,
                TraceSplit *split, KindLines *count) {
  if (run.has_value() && !state->begun.emplace(key, *run).second) {
    split->problems.push_back(
        absl::StrCat(SpecOf(kind).prefix, key, " begins twice in run ", *run));
    ++count->repeats;
    return;
  }
  if (kind == Kind::kFile && run.has_value() &&
      BeginTrace(kind, p, key, state, files, split)) {
    ++count->begins;
    ++count->traced;
    return;
  }
  ++count->repeats;
}

// A line of `run` of the trace name `trace`: the log is a daemon's, and a
// database's run counter only grows (TraceRecorder::DaemonProcess), so a
// begin of a lower run than this trace name's lines carried is a broken
// promise.
void NoteRun(Kind kind, const std::string &trace, const std::string &key,
             int64_t run, bool begin, KindState *state, TraceSplit *split) {
  split->daemon = true;
  int64_t &highest = state->highest_run[trace];
  if (begin && run < highest) {
    split->problems.push_back(absl::StrCat(SpecOf(kind).prefix, key,
                                           " begins in run ", run,
                                           " after run ", highest));
  }
  highest = std::max(highest, run);
}

// Splits the lines of one kind into trace files, by file name, counting where
// the lines went (`split->kinds`). A file's name is `<trace>@<dir>.jsonl`
// with the trace made safe (a file's later segments: `<trace>@<dir>.<n>`).
// Takes one line of a kind (SplitKind), counting where it went.
void SplitLine(Kind kind, Parsed p, KindState *state,
               absl::btree_map<std::string, std::string> *files,
               TraceSplit *split, KindLines *count) {
  std::string key = absl::StrCat(p.trace, "@", p.dir);
  bool begin = absl::StrContains(p.json, kBegin);
  std::optional<int64_t> run = RunOf(p.json);
  if (run.has_value()) NoteRun(kind, p.trace, key, *run, begin, state, split);
  if (begin && state->file_of.contains(key)) {
    BeginAgain(kind, p, key, run, state, files, split, count);
    return;
  }
  if (state->done.contains(key)) {
    ++count->after_end;
    return;
  }
  if (begin) {
    if (run.has_value()) state->begun.emplace(key, *run);
    if (BeginTrace(kind, p, key, state, files, split)) {
      ++count->begins;
      ++count->traced;
    } else {
      ++count->untraced;
    }
    return;
  }
  auto file = state->file_of.find(key);
  if (file == state->file_of.end()) {
    ++count->untraced;
    return;
  }
  if (EndsTrace(kind, p, key, state, *files, split, count)) return;
  if (kind == Kind::kDirectory) p.json = WithDb(p.json, key, state);
  absl::StrAppend(&(*files)[file->second], p.json, "\n");
  ++count->traced;
}

void SplitKind(Kind kind, const std::vector<std::string> &lines,
               absl::btree_map<std::string, std::string> *files,
               TraceSplit *split) {
  KindSpec spec = SpecOf(kind);
  KindLines &count = split->kinds[std::string(spec.module)];
  count.lines = std::ssize(lines);
  KindState state;
  for (const std::string &line : lines) {
    SplitLine(kind, Parse(line, spec.tag), &state, files, split, &count);
  }
}

// TLC's depth: the number after "The depth of the complete state graph search
// is ", up to the dot.
std::optional<int64_t> Depth(std::string_view output) {
  constexpr std::string_view kPrefix =
      "The depth of the complete state graph search is ";
  for (std::string_view line : Lines(output)) {
    if (!absl::ConsumePrefix(&line, kPrefix)) continue;
    // Digits, then the dot: nothing else is a depth, and a later line may be.
    size_t digits = 0;
    while (digits < line.size() &&
           std::isdigit(static_cast<unsigned char>(line[digits])) != 0) {
      ++digits;
    }
    int64_t depth = 0;
    if (digits < line.size() && line[digits] == '.' &&
        absl::SimpleAtoi(line.substr(0, digits), &depth)) {
      return depth;
    }
  }
  return std::nullopt;
}

// TLC's own run time for one trace, as it prints it ("01s", "01min 05s").
std::string TlcTime(std::string_view output) {
  std::vector<std::string_view> times;
  for (std::string_view line : Lines(output)) {
    if (!absl::ConsumePrefix(&line, "Finished in ")) continue;
    size_t at = line.rfind(" at (");
    if (at != std::string_view::npos) times.push_back(line.substr(0, at));
  }
  return absl::StrJoin(times, "\n");
}

// The action and the states it generated, from a line of TLC's coverage:
// `<T_Launch line 96, col 1 to line 96, col 20 of module Trace>: 3:5`.
std::optional<std::pair<std::string, int64_t>> CoverageLine(
    std::string_view line) {
  if (!absl::StartsWith(line, absl::StrCat("<", kActionPrefix))) {
    return std::nullopt;
  }
  size_t space = line.find(" line ");
  size_t colon = line.rfind(kCountsMark);
  if (space == std::string_view::npos || colon == std::string_view::npos ||
      colon < space) {
    return std::nullopt;
  }
  std::string_view name = line.substr(1, space - 1);
  for (char c : name.substr(kActionPrefix.size())) {
    if (std::isalnum(static_cast<unsigned char>(c)) == 0) return std::nullopt;
  }
  std::vector<std::string_view> counts =
      absl::StrSplit(line.substr(colon + kCountsMark.size()), ':');
  int64_t distinct = 0;
  int64_t generated = 0;
  if (counts.size() != 2 || !absl::SimpleAtoi(counts[0], &distinct) ||
      !absl::SimpleAtoi(counts[1], &generated)) {
    return std::nullopt;
  }
  return std::pair(std::string(name), distinct);
}

// Adds the states each action of the last coverage block in `output`
// generated to `coverage`. TLC's -coverage N prints a block every N minutes
// and one at the end, each counting from the start of the run: only the
// last counts the whole run, once.
void AddCoverage(std::string_view output,
                 absl::btree_map<std::string, int64_t> &coverage) {
  absl::btree_map<std::string, int64_t> last;
  for (std::string_view line : Lines(output)) {
    if (absl::StartsWith(line, kCoverageBlock)) last.clear();
    // <T_Name line ...>: distinct:generated
    if (std::optional<std::pair<std::string, int64_t>> action =
            CoverageLine(line)) {
      last[action->first] += action->second;
    }
  }
  for (const auto &[action, states] : last) coverage[action] += states;
}

// The lines of `all` that grep -A3 '^Error: ' prints.
std::vector<std::string_view> ErrorLines(
    const std::vector<std::string_view> &all) {
  std::vector<std::string_view> errors;
  int64_t printed = -1;
  for (size_t i = 0; i < all.size(); ++i) {
    if (!absl::StartsWith(all[i], "Error: ")) continue;
    auto first = static_cast<int64_t>(i);
    if (printed >= 0 && first > printed + 1) errors.emplace_back("--");
    auto last =
        static_cast<int64_t>(std::min(all.size() - 1, i + kErrorContext));
    for (int64_t j = std::max(first, printed + 1); j <= last; ++j) {
      errors.push_back(all[static_cast<size_t>(j)]);
    }
    printed = last;
  }
  return errors;
}

// The end of a failed run's output: its tail without TLC's progress lines,
// then the errors it names (the first lines of them).
std::string ErrorReport(std::string_view output) {
  std::vector<std::string_view> kept;
  for (std::string_view line : Lines(output)) {
    if (!absl::StartsWith(line, "Loading") &&
        !absl::StartsWith(line, "Parsing") &&
        !absl::StartsWith(line, "Semantic")) {
      kept.push_back(line);
    }
  }
  size_t from =
      kept.size() > kErrorTailLines ? kept.size() - kErrorTailLines : 0;
  std::string out;
  for (size_t i = from; i < kept.size(); ++i) {
    absl::StrAppend(&out, kept[i], "\n");
  }
  std::vector<std::string_view> errors = ErrorLines(Lines(output));
  if (errors.size() > kErrorLines) errors.resize(kErrorLines);
  for (std::string_view line : errors) absl::StrAppend(&out, line, "\n");
  return out;
}

bool InList(std::string_view word, std::string_view list) {
  return !word.empty() && absl::StrContains(absl::StrCat(",", list, ","),
                                            absl::StrCat(",", word, ","));
}

bool IsFinalEvent(std::string_view line) {
  return absl::StrContains(line, kClean) ||
         absl::StrContains(line, kCheckpoint);
}

}  // namespace

absl::StatusOr<std::unique_ptr<RE2>> CompilePattern(std::string_view pattern) {
  RE2::Options options;
  options.set_posix_syntax(true);
  options.set_longest_match(true);
  options.set_log_errors(false);
  auto compiled = std::make_unique<RE2>(pattern, options);
  if (!compiled->ok()) {
    return InvalidArgumentErrorBuilder()
           << "a pattern RE2 cannot read: " << pattern << ": "
           << compiled->error();
  }
  return compiled;
}

bool AnyLineMatches(std::string_view text, const RE2 &pattern) {
  std::vector<std::string_view> lines =
      text.empty() ? std::vector<std::string_view>{""} : Lines(text);
  return absl::c_any_of(lines, [&pattern](std::string_view line) {
    return RE2::PartialMatch(line, pattern);
  });
}

std::string EnvironmentValue(std::string_view entries, std::string_view name) {
  for (std::string_view entry : absl::StrSplit(entries, '\0')) {
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return "";
}

std::string Absolute(std::string_view directory, std::string_view path) {
  if (absl::StartsWith(path, "/")) return std::string(path);
  return absl::StrCat(directory, "/", path);
}

namespace {

// Sets what the line `key=value` says in `options`.
absl::Status SetOption(std::string_view line, TraceValidateOptions *options,
                       absl::btree_set<std::string> *seen) {
  absl::btree_map<std::string, std::string *> strings = {
      {"launcher", &options->launcher},
      {"run_qemu", &options->run_qemu},
      {"log", &options->log},
      {"java", &options->java},
      {"classpath", &options->classpath},
      {"trace_cfg", &options->trace_cfg},
      {"reval_cfg", &options->reval_cfg},
      {"life_cfg", &options->life_cfg},
      {"ident_cfg", &options->ident_cfg},
      {"allow_cuts", &options->allow_cuts},
      {"root", &options->root},
      {"root_cuts", &options->root_cuts},
      {"reject_trace", &options->reject_trace},
      {"reject_event", &options->reject_event},
      {"expect_failure", &options->expect_failure},
      {"cut_list", &options->cut_list},
      {"cut_list_suite", &options->cut_list_suite},
      {"exact_list", &options->exact_list},
  };
  size_t equals = line.find('=');
  if (equals == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "not key=value: " << line;
  }
  std::string key(line.substr(0, equals));
  std::string value(line.substr(equals + 1));
  seen->insert(key);
  if (key == "stage") {
    options->stage.push_back(value);
  } else if (key == "guest_arg") {
    options->guest_args.push_back(value);
  } else if (absl::btree_map<std::string, bool *> flags =
                 {{"lock", &options->lock},
                  {"daemon", &options->daemon},
                  {"uml", &options->uml}};
             flags.contains(key)) {
    if (value != "true" && value != "false") {
      return InvalidArgumentErrorBuilder() << key << " is not true or false";
    }
    *flags.at(key) = value == "true";
  } else if (auto found = strings.find(key); found != strings.end()) {
    *found->second = value;
  } else {
    return InvalidArgumentErrorBuilder() << "unknown key: " << key;
  }
  return absl::OkStatus();
}

// What a UML guest needs of its options.
absl::Status CheckUmlOptions(const TraceValidateOptions &options) {
  if (!options.uml) {
    if (!options.exact_list.empty()) {
      return InvalidArgumentErrorBuilder()
             << "exact_list is for a uml guest, whose runs repeat exactly";
    }
    return absl::OkStatus();
  }
  if (options.launcher.empty()) {
    return InvalidArgumentErrorBuilder() << "uml needs a launcher, not a log";
  }
  // The point of a UML guest is exact events: time travel on the host's
  // disks (the virtual clock drives writeback), and a seed for the guest's
  // randomness. Without them the run is no better than a QEMU one.
  for (std::string_view word : {"--time-travel=ext", "--seed"}) {
    if (!absl::c_linear_search(options.guest_args, word)) {
      return InvalidArgumentErrorBuilder()
             << "a uml guest needs " << word
             << " among its guest_args (the runner's time-travel=ext and "
                "seeded disks)";
    }
  }
  if (options.exact_list.empty()) {
    return InvalidArgumentErrorBuilder()
           << "a uml guest needs exact_list (its runs repeat exactly, so "
              "their numbers are pinned: test/qemu/trace_exact.txt)";
  }
  return absl::OkStatus();
}

}  // namespace

std::vector<std::string> GuestArgv(const TraceValidateOptions &options,
                                   std::string_view cwd) {
  std::vector<std::string> argv = {Absolute(cwd, options.launcher)};
  if (!options.uml) argv.push_back(Absolute(cwd, options.run_qemu));
  absl::c_copy(options.guest_args, std::back_inserter(argv));
  return argv;
}

int ShellExitStatus(int wait_status) {
  // A shell reports a signal's death as 128 plus its number.
  constexpr int kSignalBase = 128;
  return WIFEXITED(wait_status) ? WEXITSTATUS(wait_status)
                                : kSignalBase + WTERMSIG(wait_status);
}

std::string GuestFailure(std::string_view output, int wait_status) {
  std::vector<std::string_view> lines = Lines(output);
  size_t from =
      lines.size() > kGuestTailLines ? lines.size() - kGuestTailLines : 0;
  std::string out;
  for (size_t i = from; i < lines.size(); ++i) {
    absl::StrAppend(&out, lines[i], "\n");
  }
  absl::StrAppend(&out, kName, "FAIL: the guest run failed (exit status ",
                  ShellExitStatus(wait_status), ")\n");
  return out;
}

absl::StatusOr<std::string> ReadSerialLog(const TraceValidateOptions &options,
                                          std::string_view cwd,
                                          std::string_view undeclared_dir) {
  if (!options.log.empty()) return ReadFileToString(Absolute(cwd, options.log));
  return ReadFileToString(Absolute(undeclared_dir, "serial.log"));
}

absl::StatusOr<TraceValidateOptions> ParseTraceValidateOptions(
    std::string_view text) {
  TraceValidateOptions options;
  absl::btree_set<std::string> seen;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    RETURN_IF_ERROR(SetOption(line, &options, &seen));
  }
  for (std::string_view key : {"java", "classpath", "lock", "trace_cfg",
                               "reval_cfg", "life_cfg", "ident_cfg"}) {
    if (!seen.contains(std::string(key))) {
      return InvalidArgumentErrorBuilder() << "missing key: " << key;
    }
  }
  // A pattern the tool cannot read fails the check before anything runs.
  RETURN_IF_ERROR(CompilePattern(options.reject_event).status());
  RETURN_IF_ERROR(CompilePattern(options.expect_failure).status());
  if (options.log.empty() == options.launcher.empty()) {
    return InvalidArgumentErrorBuilder()
           << "exactly one of log and launcher is needed";
  }
  if (!options.launcher.empty() && options.run_qemu.empty() && !options.uml) {
    return InvalidArgumentErrorBuilder() << "a launcher needs run_qemu";
  }
  RETURN_IF_ERROR(CheckUmlOptions(options));
  if (options.cut_list.empty() != options.cut_list_suite.empty()) {
    return InvalidArgumentErrorBuilder()
           << "cut_list and cut_list_suite go together";
  }
  return options;
}

TraceSplit SplitTraces(std::string_view serial) {
  TraceSplit split;
  absl::btree_map<std::string, std::string> directories;
  absl::btree_map<std::string, std::string> files;
  absl::btree_map<std::string, std::string> nodeids;
  absl::btree_map<std::string, std::string> identities;
  split.trace_lines = TaggedLines(serial, SpecOf(Kind::kDirectory).tag);
  std::vector<std::string> reval = TaggedLines(serial, SpecOf(Kind::kFile).tag);
  std::vector<std::string> life =
      TaggedLines(serial, SpecOf(Kind::kNodeId).tag);
  std::vector<std::string> ident =
      TaggedLines(serial, SpecOf(Kind::kIdentity).tag);
  split.trace_line_count = std::ssize(split.trace_lines);
  split.reval_line_count = std::ssize(reval);
  split.life_line_count = std::ssize(life);
  split.ident_line_count = std::ssize(ident);
  SplitKind(Kind::kDirectory, split.trace_lines, &directories, &split);
  SplitKind(Kind::kFile, reval, &files, &split);
  SplitKind(Kind::kNodeId, life, &nodeids, &split);
  SplitKind(Kind::kIdentity, ident, &identities, &split);
  auto add = [&split](Kind kind,
                      const absl::btree_map<std::string, std::string> &m) {
    KindSpec spec = SpecOf(kind);
    for (const auto &[file, contents] : m) {
      split.files.push_back(TraceFile{
          .name = absl::StrCat(spec.prefix, absl::StripSuffix(file, ".jsonl")),
          .module = std::string(spec.module),
          .contents = contents});
    }
  };
  add(Kind::kDirectory, directories);
  add(Kind::kFile, files);
  add(Kind::kNodeId, nodeids);
  add(Kind::kIdentity, identities);
  return split;
}

std::string RootFileName(std::string_view root) {
  // `<trace>@<dir>`, as BeginTrace names a trace's file: the trace made
  // safe, the directory as it is.
  size_t at = root.rfind('@');
  if (at == std::string_view::npos) return Safe(root);
  return absl::StrCat(Safe(root.substr(0, at)), root.substr(at));
}

std::string CutCategory(std::string_view json) {
  // sed 's/.*"why":"\([a-z-]*\): .*/\1/': the last `"why":"` that a category
  // and ": " follow.
  for (size_t at = json.rfind(kWhy); at != std::string_view::npos;
       at = at == 0 ? std::string_view::npos : json.rfind(kWhy, at - 1)) {
    size_t start = at + kWhy.size();
    size_t end = start;
    while (end < json.size() &&
           ((json[end] >= 'a' && json[end] <= 'z') || json[end] == '-')) {
      ++end;
    }
    if (json.substr(end, 2) == ": ") {
      return std::string(json.substr(start, end - start));
    }
  }
  return "";
}

namespace {

// The value of `text` if awk reads it as a number: an optional sign, digits
// with an optional fraction, an optional exponent, and nothing else. Only
// these characters can be in one (no blank, no inf, nan or hex float, which
// SimpleAtod would take); SimpleAtod reads the shape, and refuses what is not
// one (`1e`, `.`, `1e5e5`). One too large for a double is infinity, as awk's
// own conversion has it.
std::optional<double> AwkNumber(std::string_view text) {
  if (text.find_first_not_of("0123456789+-.eE") != std::string_view::npos) {
    return std::nullopt;
  }
  double value = 0;
  if (!absl::SimpleAtod(text, &value)) return std::nullopt;
  return value;
}

// awk's `==` on two fields: numerically when both look like numbers, else as
// strings.
bool AwkEqual(std::string_view a, std::string_view b) {
  std::optional<double> x = AwkNumber(a);
  std::optional<double> y = AwkNumber(b);
  if (x.has_value() && y.has_value()) return std::is_eq(*x <=> *y);
  return a == b;
}

// The root's lines of the run, as the last of its directory and the others of
// its trace name after that (not the final step's).
int64_t LinesAfterTheRoot(const TraceSplit &split, std::string_view root) {
  size_t at = root.rfind('@');
  // A root is `<trace>@<dir>`; without an `@` both of these are all of it.
  std::string_view trace = root.substr(0, at);
  std::string_view dir = root.substr(at + 1);
  size_t first = 0;
  for (size_t i = 0; i < split.trace_lines.size(); ++i) {
    Parsed p = Parse(split.trace_lines[i], SpecOf(Kind::kDirectory).tag);
    if (AwkEqual(p.trace, trace) && AwkEqual(p.dir, dir)) first = i + 1;
  }
  int64_t after = 0;
  for (size_t i = first; i < split.trace_lines.size(); ++i) {
    Parsed p = Parse(split.trace_lines[i], SpecOf(Kind::kDirectory).tag);
    if (AwkEqual(p.trace, trace) && !IsFinalEvent(split.trace_lines[i])) {
      ++after;
    }
  }
  return after;
}

// What is said of the root trace: it must have events and reach the run's
// final event, or end at a cut of the categories `root_cuts`. Uncut, its last
// line is a clean or checkpoint (FinishRun's last step, written for every
// traced directory at once), and nothing of the run (no line of this trace
// name, of any directory) follows it but that same step's lines.
CutCheck CheckRoot(const TraceSplit &split, std::string_view root,
                   std::string_view root_cuts, std::string_view root_end,
                   std::string_view root_contents) {
  CutCheck check;
  int64_t after = LinesAfterTheRoot(split, root);
  std::vector<std::string_view> lines = Lines(root_contents);
  std::string_view root_last = lines.empty() ? "" : lines.back();
  check.bad_cuts = 1;
  if (root_contents.empty()) {
    absl::StrAppend(&check.report, kName, "ROOT MISSING: no trace ", root,
                    "\n");
  } else if (NewlineCount(root_contents) < 2) {
    absl::StrAppend(&check.report, kName, "ROOT WITHOUT EVENTS: ", root,
                    " has only its begin line\n");
  } else if (!root_end.empty() && !InList(CutCategory(root_end), root_cuts)) {
    absl::StrAppend(&check.report, kName, "ROOT CUT SHORT: ", root,
                    " ends before the end of the run (allowed: ",
                    root_cuts.empty() ? "none" : root_cuts, "): ", root_end,
                    "\n");
  } else if (root_end.empty() && (!IsFinalEvent(root_last) || after != 0)) {
    absl::StrAppend(&check.report, kName, "ROOT CUT SHORT: ", root,
                    " ends before the run's final event (", after,
                    " later lines of the run): ", root_last, "\n");
  } else {
    check.bad_cuts = 0;
    absl::StrAppend(&check.report, kName, root, " reaches ",
                    root_end.empty() ? "" : "a cut it may end at: ",
                    root_end.empty() ? "the end of the run" : root_end, "\n");
  }
  return check;
}

}  // namespace

CutCheck CheckCuts(const TraceSplit &split, std::string_view allow_cuts,
                   std::string_view root, std::string_view root_cuts,
                   std::string_view root_contents) {
  CutCheck check;
  std::string root_end;
  if (!split.ends.empty()) {
    absl::StrAppend(&check.report, kName,
                    "traces that end at a step the model does not have:\n");
    for (const auto &[key, json] : split.ends) {
      absl::StrAppend(&check.report, "  ", key, ": ", json, "\n");
      if (key == root) root_end = json;
      if (absl::StrContains(json, kGone)) continue;
      std::string category = CutCategory(json);
      if (!InList(category, allow_cuts)) {
        absl::StrAppend(&check.report, kName, "CUT NOT ALLOWED: ", key,
                        " ends at a cut of category '", category,
                        "' (allowed: ", allow_cuts, ")\n");
        ++check.bad_cuts;
      }
    }
  }
  if (root.empty()) return check;
  CutCheck rooted = CheckRoot(split, root, root_cuts, root_end, root_contents);
  absl::StrAppend(&check.report, rooted.report);
  check.bad_cuts += rooted.bad_cuts;
  return check;
}

absl::StatusOr<TraceTally> TraceTally::Create(std::string reject_trace,
                                              std::string reject_event) {
  ASSIGN_OR_RETURN(std::unique_ptr<RE2> pattern, CompilePattern(reject_event));
  return TraceTally(std::move(reject_trace), std::move(reject_event),
                    std::move(pattern));
}

TraceTally::TraceTally(std::string reject_trace, std::string reject_event,
                       std::unique_ptr<RE2> reject_pattern)
    : reject_trace_(std::move(reject_trace)),
      reject_event_(std::move(reject_event)),
      reject_pattern_(std::move(reject_pattern)) {}

std::string TraceTally::Add(const TraceFile &file, int tlc_status,
                            std::string_view output) {
  int64_t events = NewlineCount(file.contents) - kHeaderLines;
  KindTally &kind = kinds_[file.module];
  ++kind.traces;
  kind.events += events;
  kind.tlc_seconds += TlcSeconds(output);
  kind.states += TlcStates(output);
  if (events == 0) {
    ++empty_;
    return "";
  }
  std::optional<int64_t> found = Depth(output);
  if (tlc_status != 0 || !found.has_value()) {
    ++errors_;
    return absl::StrCat(ErrorReport(output), kName, "ERROR: TLC failed on ",
                        file.name, " (exit status ", tlc_status, ")\n");
  }
  int64_t depth = *found;
  if (depth == events + 1) {
    // Only a valid trace's steps are actions the code took: TLC also
    // counts the steps it matched in a trace it then could not explain.
    AddCoverage(output, coverage_);
    ++valid_;
    ++kind.valid;
    kind.validated += events;
    return absl::StrCat(kName, "valid: ", file.name, " (", events,
                        " events, TLC ", TlcTime(output), ")\n");
  }
  // No initial state matches the trace's begin line (TLC still reports a
  // depth of 1 then): the begin line is the first thing not explained.
  for (std::string_view line : Lines(output)) {
    if (absl::StartsWith(
            line,
            "Finished computing initial states: 0 distinct states generated")) {
      depth = 0;
    }
  }
  std::string bad(LineAt(file.contents, depth + kHeaderLines));
  std::string explained =
      depth == 0
          ? "no initial state of the model matches its begin line"
          : absl::StrCat("the model explains ", depth - 1, " of ", events,
                         " events; the first it cannot (event ", depth, ")");
  if (file.name == reject_trace_) {
    if (AnyLineMatches(bad, *reject_pattern_)) rejected_as_expected_ = true;
    return absl::StrCat(kName, "rejected: ", file.name, ": ", explained,
                        ":\n  ", bad, "\n");
  }
  ++invalid_;
  std::string out = absl::StrCat(kName, "INVALID: ", file.name, ": ", explained,
                                 ":\n  ", bad, "\n");
  if (depth >= 2) {
    absl::StrAppend(&out, "  after: ",
                    LineAt(file.contents, depth + kHeaderLines - 1), "\n");
  }
  return out;
}

std::string TraceTally::Summary() const {
  std::string out = absl::StrCat(
      kName,
      "action coverage (states that matched an event, over the valid "
      "traces):\n");
  for (const auto &[action, count] : coverage_) {
    absl::StrAppend(&out, absl::StrFormat("  %-24s %d\n", action, count));
  }
  absl::StrAppend(&out, kName, valid_, " valid, ", invalid_, " invalid, ",
                  errors_, " TLC errors, ", empty_, " without events\n");
  return out;
}

bool TraceTally::Passed(int bad_cuts, std::string *out) const {
  if (!reject_trace_.empty()) {
    if (rejected_as_expected_ && errors_ == 0) {
      absl::StrAppend(out, kName, "PASS: ", reject_trace_,
                      " was rejected at the expected event\n");
      return true;
    }
    absl::StrAppend(out, kName, "FAIL: expected ", reject_trace_,
                    " to be rejected at an event matching: ", reject_event_,
                    "\n");
    return false;
  }
  if (invalid_ != 0 || errors_ != 0 || valid_ == 0 || bad_cuts != 0) {
    absl::StrAppend(out, kName, "FAIL\n");
    return false;
  }
  absl::StrAppend(out, kName, "PASS\n");
  return true;
}

std::string TraceTally::Table(const TraceSplit &split) const {
  std::string out = absl::StrCat(
      kName,
      "table: of each kind, where its lines went, its traces and events, the "
      "share of its events checked, and TLC's time and states:\n",
      absl::StrFormat("  %-14s %7s %6s %6s %7s %9s %5s %9s %8s %6s %6s %9s\n",
                      "kind", "lines", "traces", "valid", "events", "validated",
                      "cuts", "after-cut", "untraced", "share", "tlc-s",
                      "states"));
  for (const auto &[module, lines] : split.kinds) {
    auto found = kinds_.find(module);
    KindTally tally = found == kinds_.end() ? KindTally{} : found->second;
    int64_t events = lines.traced - lines.begins;
    // Every event the run recorded in a trace: those in the traces' files,
    // each cut (the step the model lacks) and what came after one. Lines
    // before any begin of their key are of no trace; a gone line loses
    // nothing.
    int64_t recorded = events + lines.cuts + lines.after_end;
    // chosen: per mille, printed as a percentage with one decimal.
    constexpr int64_t kPerMille = 1000;
    constexpr int64_t kTenthsPerPercent = 10;
    int64_t share = recorded == 0 ? 0 : tally.validated * kPerMille / recorded;
    absl::StrAppend(
        &out, absl::StrFormat(
                  "  %-14s %7d %6d %6d %7d %9d %5d %9d %8d %4d.%d%% %6d "
                  "%9d\n",
                  module, lines.lines, lines.begins, tally.valid, events,
                  tally.validated, lines.cuts, lines.after_end, lines.untraced,
                  share / kTenthsPerPercent, share % kTenthsPerPercent,
                  tally.tlc_seconds, tally.states));
  }
  return out;
}

namespace {

// The seconds one word of TLC's time stands for ("05s", "01min", "02h"); 0
// for any other word (TLC's milliseconds, under a second, count as 0).
int64_t WordSeconds(std::string_view word) {
  // chosen: the factors of TLC's units.
  constexpr int64_t kSecondsPerMinute = 60;
  constexpr int64_t kSecondsPerHour = 3600;
  std::optional<int64_t> n = LeadingNumber(word);
  if (!n.has_value()) return 0;
  if (absl::EndsWith(word, "min")) return *n * kSecondsPerMinute;
  if (absl::EndsWith(word, "h")) return *n * kSecondsPerHour;
  if (absl::EndsWith(word, "s") && !absl::EndsWith(word, "ms")) return *n;
  return 0;
}

}  // namespace

int64_t TlcSeconds(std::string_view output) {
  int64_t seconds = 0;
  for (std::string_view line : Lines(output)) {
    if (!absl::ConsumePrefix(&line, "Finished in ")) continue;
    size_t at = line.rfind(" at (");
    if (at != std::string_view::npos) line = line.substr(0, at);
    seconds = 0;  // The last such line counts.
    for (std::string_view word : absl::StrSplit(line, ' ', absl::SkipEmpty())) {
      seconds += WordSeconds(word);
    }
  }
  return seconds;
}

int64_t TlcStates(std::string_view output) {
  int64_t states = 0;
  for (std::string_view line : Lines(output)) {
    // The summary line, "N states generated, M distinct states found, ...";
    // not a progress line ("Progress(3) at ...: N states generated (...)").
    if (!absl::StrContains(line, " states generated, ")) continue;
    if (std::optional<int64_t> n = LeadingNumber(line)) states = *n;
  }
  return states;
}

namespace {

// The why of a cut line, as the line spells it: the JSON string after
// `"why":"`, up to its closing quote.
std::string StringField(std::string_view json, std::string_view opening);

std::string WhyOf(std::string_view json) { return StringField(json, kWhy); }

// The path a cut line says its trace began at ("path"), "?" if it says
// none.
std::string PathOf(std::string_view json) {
  constexpr std::string_view kPath = R"("path":")";
  if (!absl::StrContains(json, kPath)) return "?";
  return StringField(json, kPath);
}

// The JSON string after the last `opening` (`"name":"`) of `json`, up to its
// closing quote, as the line spells it; "" if there is none.
std::string StringField(std::string_view json, std::string_view opening) {
  size_t at = json.rfind(opening);
  if (at == std::string_view::npos) return "";
  std::string_view rest = json.substr(at + opening.size());
  size_t end = 0;
  while (end < rest.size() && rest[end] != '"') {
    end += rest[end] == '\\' ? 2 : 1;
  }
  return std::string(rest.substr(0, std::min(end, rest.size())));
}

// A cut of a run: its list line, where it fell (for a report) and the events
// of its trace before it.
struct RunCut {
  std::string line;
  std::string where;
  int64_t events = 0;
  auto operator<=>(const RunCut &) const = default;
};

// A run's cuts, in the order of the list lines.
std::vector<RunCut> CutsOf(const TraceSplit &split, std::string_view suite) {
  std::vector<RunCut> cuts;
  absl::btree_map<std::string, int> seen;
  for (size_t i = 0; i < split.ends.size(); ++i) {
    const auto &[key, json] = split.ends[i];
    if (!absl::StrContains(json, kCut)) continue;
    std::string_view kind =
        absl::StartsWith(key, SpecOf(Kind::kFile).prefix) ? "file" : "dir";
    std::string what =
        absl::StrCat(suite, " ", kind, " ", WhyOf(json), " at ", PathOf(json));
    std::string line = absl::StrCat(what, " #", ++seen[what]);
    cuts.push_back(
        RunCut{.line = line,
               .where = absl::StrCat(key, " after ", split.end_events[i],
                                     " events: ", json),
               .events = split.end_events[i]});
  }
  // The #n of a line counts its kind, why and path in the order the cuts
  // came in, which may not be the order of the lines.
  absl::c_sort(cuts);
  return cuts;
}

}  // namespace

std::vector<std::string> CutLines(const TraceSplit &split,
                                  std::string_view suite) {
  std::vector<std::string> lines;
  for (RunCut &cut : CutsOf(split, suite)) {
    lines.push_back(std::move(cut.line));
  }
  return lines;
}

CutCheck CheckCutList(const TraceSplit &split, std::string_view suite,
                      std::string_view listed) {
  CutCheck check;
  absl::btree_multiset<std::string> expected;
  std::string prefix = absl::StrCat(suite, " ");
  for (std::string_view line : Lines(listed)) {
    if (absl::StartsWith(line, prefix)) expected.emplace(line);
  }
  absl::StrAppend(&check.report, kName, "the cuts of ", suite,
                  " (test/qemu/trace_cuts.txt), and where each fell:\n");
  for (const RunCut &cut : CutsOf(split, suite)) {
    absl::StrAppend(&check.report, "  ", cut.line, ": ", cut.where, "\n");
    auto found = expected.find(cut.line);
    if (found != expected.end()) {
      expected.erase(found);
      continue;
    }
    absl::StrAppend(&check.report, kName, "CUT NOT LISTED: ", cut.line,
                    " (a new cut: list it with a Grows: trailer, or fix "
                    "what made it)\n");
    ++check.bad_cuts;
  }
  for (const std::string &line : expected) {
    absl::StrAppend(&check.report, kName, "LISTED CUT NOT REACHED: ", line,
                    " (delete the line: the list only shrinks)\n");
    ++check.bad_cuts;
  }
  return check;
}

int64_t TraceTally::ValidOf(std::string_view module) const {
  auto found = kinds_.find(std::string(module));
  return found == kinds_.end() ? 0 : found->second.valid;
}

int64_t TraceTally::ValidatedOf(std::string_view module) const {
  auto found = kinds_.find(std::string(module));
  return found == kinds_.end() ? 0 : found->second.validated;
}

namespace {

// What the exact list pins for one suite: by kind (the TLC module) the valid
// traces and the validated events, by cut (its list line less the suite) the
// events before it.
struct Pins {
  absl::btree_map<std::string, std::pair<int64_t, int64_t>> kinds;
  absl::btree_map<std::string, int64_t> cuts;
  bool any = false;
};

// What is wrong with the rest of a `cut` line (`<cut key> after <events>`),
// or "" when it is pinned into `pins`.
std::string_view PinCut(std::string_view rest, Pins *pins) {
  constexpr std::string_view kAfter = " after ";
  size_t after = rest.rfind(kAfter);
  int64_t events = 0;
  if (after == std::string_view::npos ||
      !absl::SimpleAtoi(rest.substr(after + kAfter.size()), &events)) {
    return "a cut line needs `after <events>`";
  }
  if (!pins->cuts.emplace(rest.substr(0, after), events).second) {
    return "the cut is pinned twice";
  }
  return "";
}

// What is wrong with the rest of a `kind` line (`<module> valid N events
// M`), or "" when it is pinned into `pins`.
std::string_view PinKind(std::string_view rest, Pins *pins) {
  // The words: module, "valid", N, "events", M.
  constexpr size_t kWords = 5;
  constexpr size_t kValidWord = 1;
  constexpr size_t kValidCount = 2;
  constexpr size_t kEventsWord = 3;
  constexpr size_t kEventsCount = 4;
  std::vector<std::string_view> words = absl::StrSplit(rest, ' ');
  int64_t valid = 0;
  int64_t events = 0;
  if (words.size() != kWords || words[kValidWord] != "valid" ||
      words[kEventsWord] != "events" ||
      !absl::SimpleAtoi(words[kValidCount], &valid) ||
      !absl::SimpleAtoi(words[kEventsCount], &events)) {
    return "a kind line is `kind <module> valid N events M`";
  }
  if (!pins->kinds.emplace(std::string(words[0]), std::make_pair(valid, events))
           .second) {
    return "the kind is pinned twice";
  }
  return "";
}

// Reads the lines of `suite` in `expected` into `pins`; each line it cannot
// read, or that repeats one, is a bad cut of `check`.
Pins ReadPins(std::string_view suite, std::string_view expected,
              CutCheck *check) {
  Pins pins;
  std::string prefix = absl::StrCat(suite, " ");
  for (std::string_view line : Lines(expected)) {
    std::string_view rest = line;
    if (!absl::ConsumePrefix(&rest, prefix)) continue;
    pins.any = true;
    std::string_view wrong;
    if (absl::ConsumePrefix(&rest, "cut ")) {
      wrong = PinCut(rest, &pins);
    } else if (absl::ConsumePrefix(&rest, "kind ")) {
      wrong = PinKind(rest, &pins);
    } else {
      wrong = "a line is a `kind` or a `cut` line";
    }
    if (wrong.empty()) continue;
    absl::StrAppend(&check->report, kName, "EXACT MISMATCH: ", suite, ": ",
                    wrong, ": ", line, "\n");
    ++check->bad_cuts;
  }
  return pins;
}

// One difference between a run and its pins.
void Mismatch(CutCheck *check, std::string_view what, std::string_view said) {
  absl::StrAppend(&check->report, kName, "EXACT MISMATCH: ", what, ": ", said,
                  "\n");
  ++check->bad_cuts;
}

// The run's valid traces and validated events of each kind against the pins.
CutCheck CompareKinds(std::string_view suite, const Pins &pins,
                      const TraceTally &tally) {
  CutCheck check;
  absl::btree_set<std::string> unreached;
  for (const auto &[module, numbers] : pins.kinds) unreached.insert(module);
  for (std::string_view module :
       {"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"}) {
    std::string what = absl::StrCat(suite, " kind ", module);
    int64_t valid = tally.ValidOf(module);
    int64_t events = tally.ValidatedOf(module);
    auto pinned = pins.kinds.find(std::string(module));
    if (pinned == pins.kinds.end()) {
      Mismatch(
          &check, what,
          absl::StrCat("no pinned count, actual ", valid, " valid traces"));
      continue;
    }
    unreached.erase(std::string(module));
    auto [pinned_valid, pinned_events] = pinned->second;
    if (pinned_valid == 0 || pinned_events == 0) {
      Mismatch(&check, what,
               "pinned at 0 (a daemon's run has valid traces of every kind)");
      continue;
    }
    if (pinned_valid != valid) {
      Mismatch(&check, what,
               absl::StrCat("expected ", pinned_valid, " valid traces, actual ",
                            valid));
    }
    if (pinned_events != events) {
      Mismatch(&check, what,
               absl::StrCat("expected ", pinned_events,
                            " events validated, actual ", events));
    }
  }
  for (const std::string &module : unreached) {
    Mismatch(&check, absl::StrCat(suite, " kind ", module),
             "pinned, but the daemon's recorder writes no such kind");
  }
  return check;
}

// The events before each of the run's cuts against the pins.
CutCheck CompareCuts(const TraceSplit &split, std::string_view suite,
                     const Pins &pins) {
  CutCheck check;
  std::string prefix = absl::StrCat(suite, " ");
  absl::btree_map<std::string, int64_t> pinned_cuts = pins.cuts;
  for (const RunCut &cut : CutsOf(split, suite)) {
    std::string key = cut.line.substr(prefix.size());
    std::string what = absl::StrCat(suite, " cut ", key);
    auto pinned = pinned_cuts.find(key);
    if (pinned == pinned_cuts.end()) {
      Mismatch(&check, what,
               absl::StrCat("no pinned position, actual after ", cut.events,
                            " events"));
      continue;
    }
    if (pinned->second != cut.events) {
      Mismatch(&check, what,
               absl::StrCat("expected after ", pinned->second,
                            " events, actual ", cut.events));
    }
    pinned_cuts.erase(pinned);
  }
  for (const auto &[key, events] : pinned_cuts) {
    Mismatch(&check, absl::StrCat(suite, " cut ", key),
             absl::StrCat("pinned after ", events,
                          " events, the run has no such cut"));
  }
  return check;
}

}  // namespace

CutCheck CheckExact(const TraceSplit &split, const TraceTally &tally,
                    std::string_view suite, std::string_view expected) {
  CutCheck check;
  Pins pins = ReadPins(suite, expected, &check);
  if (!pins.any) {
    Mismatch(&check, suite, "no line of the exact list");
    return check;
  }
  for (const CutCheck &part :
       {CompareKinds(suite, pins, tally), CompareCuts(split, suite, pins)}) {
    absl::StrAppend(&check.report, part.report);
    check.bad_cuts += part.bad_cuts;
  }
  if (check.bad_cuts == 0) {
    absl::StrAppend(&check.report, kName, "the pinned numbers of ", suite,
                    " hold: ", pins.kinds.size(), " kinds, ", pins.cuts.size(),
                    " cuts (test/qemu/trace_exact.txt)\n");
  }
  return check;
}

CutCheck CheckRun(const TraceSplit &split, const TraceTally &tally,
                  const TraceValidateOptions &options,
                  std::string_view cut_list, std::string_view root_contents,
                  std::string_view exact) {
  std::string allow_cuts = options.allow_cuts;
  if (!options.cut_list.empty()) {
    allow_cuts = ListedCategories(cut_list, options.cut_list_suite);
  }
  CutCheck check = CheckCuts(split, allow_cuts, options.root, options.root_cuts,
                             root_contents);
  for (const std::string &problem : split.problems) {
    absl::StrAppend(&check.report, kName, "PROBLEM: ", problem, "\n");
    ++check.bad_cuts;
  }
  // The daemon's recorder stamps every line with its run and writes all
  // four kinds (dcfs/testonly/main_recorder.cc), and every traced guest
  // suite makes each (formal/README.md:how-much-of-the-guests-runs-is-checked).
  if (split.daemon && !options.daemon) {
    absl::StrAppend(&check.report, kName,
                    "UNDECLARED DAEMON: lines carry run numbers but the target "
                    "does not declare daemon\n");
    ++check.bad_cuts;
  }
  if (options.daemon) {
    if (!split.daemon) {
      absl::StrAppend(&check.report, kName,
                      "NO RUN NUMBER: a daemon's run whose lines carry no run "
                      "number (main_recorder.cc's DaemonProcess)\n");
      ++check.bad_cuts;
    }
    for (std::string_view module :
         {"Trace", "RevalTrace", "LifetimeTrace", "IdentTrace"}) {
      if (tally.ValidOf(module) == 0) {
        absl::StrAppend(&check.report, kName, "NO VALID TRACE: ", module,
                        " (a daemon's run writes every kind)\n");
        ++check.bad_cuts;
      }
    }
  }
  std::vector<CutCheck> more;
  if (!options.cut_list.empty()) {
    more.push_back(CheckCutList(split, options.cut_list_suite, cut_list));
  }
  // A UML guest repeats exactly, so its numbers are pinned; a QEMU guest's
  // move by a few from run to run, and keep the rule above.
  if (options.uml) {
    more.push_back(CheckExact(split, tally, options.cut_list_suite, exact));
  }
  for (const CutCheck &each : more) {
    absl::StrAppend(&check.report, each.report);
    check.bad_cuts += each.bad_cuts;
  }
  return check;
}

std::string ListedCategories(std::string_view listed, std::string_view suite) {
  absl::btree_set<std::string> categories;
  std::string prefix = absl::StrCat(suite, " ");
  for (std::string_view line : Lines(listed)) {
    if (!absl::ConsumePrefix(&line, prefix)) continue;
    // `<kind> <category>: ...`: the word after the kind, up to its colon.
    size_t space = line.find(' ');
    if (space == std::string_view::npos) continue;
    std::string_view why = line.substr(space + 1);
    size_t colon = why.find(':');
    if (colon != std::string_view::npos) {
      categories.emplace(why.substr(0, colon));
    }
  }
  return absl::StrJoin(categories, ",");
}

int ParallelRuns(int hardware_threads, std::string_view cpu_max, int most) {
  int cpus = hardware_threads;
  std::vector<std::string_view> fields =
      absl::StrSplit(cpu_max, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  int64_t allowed = 0;
  int64_t period = 0;
  if (fields.size() == 2 && absl::SimpleAtoi(fields[0], &allowed) &&
      absl::SimpleAtoi(fields[1], &period) && period > 0) {
    cpus =
        std::min<int>(cpus, static_cast<int>((allowed + period - 1) / period));
  }
  return std::clamp(cpus, 1, most);
}

int TlcWorkers(int limit, int jobs) {
  return std::max(1, std::min(limit, jobs));
}

TlcRuns RunTlcOnAll(const std::vector<TraceFile> &files, int limit,
                    TlcRunner runner) {
  absl::FixedArray<TlcAnswer> answers(files.size());
  std::atomic<size_t> next = 0;
  auto worker = [&] {
    for (size_t i = next++; i < files.size(); i = next++) {
      if (NewlineCount(files[i].contents) < 2) continue;
      TlcAnswer &answer = answers[i];
      answer.ran = true;
      absl::StatusOr<ProgramRun> run = runner(files[i]);
      if (!run.ok()) {
        answer.status = kTlcNotStarted;
        answer.output = absl::StrCat(
            "Error: could not run TLC: ", run.status().ToString(), "\n");
        continue;
      }
      answer.status = ShellExitStatus(run->wait_status);
      answer.output = std::move(run->output);
    }
  };
  int jobs = 0;
  for (const TraceFile &file : files) {
    if (NewlineCount(file.contents) >= 2) ++jobs;
  }
  std::vector<std::thread> threads;
  for (int i = 1; i < TlcWorkers(limit, jobs); ++i) {
    threads.emplace_back(worker);
  }
  worker();
  for (std::thread &thread : threads) thread.join();
  TlcRuns runs = {.workers = 1 + static_cast<int>(threads.size())};
  runs.answers.reserve(answers.size());
  for (TlcAnswer &answer : answers) runs.answers.push_back(std::move(answer));
  return runs;
}

std::string TallyTlcAnswers(const std::vector<TraceFile> &files,
                            const std::vector<TlcAnswer> &answers,
                            TraceTally &tally) {
  std::string out;
  for (size_t i = 0; i < files.size(); ++i) {
    absl::StrAppend(&out,
                    tally.Add(files[i], answers[i].ran ? answers[i].status : 0,
                              answers[i].output));
  }
  return out;
}

}  // namespace dcfs
