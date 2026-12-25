// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_runners.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "tools/guest_test_graph.h"

namespace dcfs {
namespace {

// The words of a non-comment line of the workflow that `ci` holds, that
// start with `lead` and go on to the first character not in a label or tag.
// `*open` is set for a word that a `${{` expression goes on from.
std::vector<std::pair<std::string, bool>> CiWords(std::string_view ci,
                                                  std::string_view lead) {
  std::vector<std::pair<std::string, bool>> words;
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    // No comment test: RunText has dropped the comments of what this reads.
    if (line.empty()) continue;
    for (size_t at = line.find(lead); at != std::string_view::npos;
         at = line.find(lead, at + 1)) {
      size_t end = at + lead.size();
      while (end < line.size() &&
             (absl::ascii_isalnum(static_cast<unsigned char>(line[end])) ||
              absl::StrContains("_/:.-", line[end]))) {
        ++end;
      }
      words.emplace_back(
          std::string(line.substr(at + lead.size(), end - at - lead.size())),
          end < line.size() && line[end] == '$');
    }
  }
  return words;
}

// The indent of a line, and its text without it.
size_t Indent(std::string_view line) {
  return line.size() - absl::StripLeadingAsciiWhitespace(line).size();
}

// Whether the value of an `if:` is the literal false.
bool IsFalse(std::string_view value) {
  value = absl::StripAsciiWhitespace(value);
  absl::ConsumePrefix(&value, "${{");
  absl::ConsumeSuffix(&value, "}}");
  return absl::StripAsciiWhitespace(value) == "false";
}

// What the workflow runs: the `run:` text of each step whose `if:` is not
// the literal false, without comment lines. A label or tag elsewhere (a
// `name:`, an `env:`, a comment, a step that never runs) runs nothing.
class RunText {
 public:
  std::string Of(std::string_view ci) {
    for (std::string_view raw : absl::StrSplit(ci, '\n')) Line(raw);
    EndStep();
    return std::move(text_);
  }

 private:
  void Line(std::string_view raw) {
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    // No comment test: JobsOf has dropped the comment lines of a job's text.
    if (line.empty()) return;
    size_t indent = Indent(raw);
    if (line == "steps:") {
      EndStep();
      steps_ = indent;
      step_.reset();
      return;
    }
    bool item = absl::StartsWith(line, "- ");
    if (steps_.has_value() && indent <= *steps_ && !item) {
      EndStep();
      steps_.reset();
      step_.reset();
    }
    if (!steps_.has_value()) return;
    if (item && (!step_.has_value() || indent <= *step_)) {
      EndStep();
      step_ = indent;
    }
    // A line under `steps:` before the first step's `- `: not a workflow
    // we read, so it runs nothing.
    if (!step_.has_value()) return;
    if (in_block_ && indent > key_) {
      run_.append(line).append("\n");
      return;
    }
    in_block_ = false;
    size_t key_indent = indent;
    if (absl::ConsumePrefix(&line, "- ")) {
      key_indent = indent + 2;
      line = absl::StripLeadingAsciiWhitespace(line);
    }
    Key(line, key_indent, *step_);
  }

  void Key(std::string_view line, size_t indent, size_t step) {
    if (indent != step + 2) return;
    if (absl::ConsumePrefix(&line, "if:")) {
      never_ = IsFalse(line);
    } else if (absl::ConsumePrefix(&line, "run:")) {
      line = absl::StripAsciiWhitespace(line);
      in_block_ = line.empty() || line.front() == '|' || line.front() == '>';
      key_ = indent;
      if (!in_block_) run_.append(line).append("\n");
    }
  }

  void EndStep() {
    if (!never_) text_.append(run_);
    run_.clear();
    never_ = false;
    in_block_ = false;
  }

  std::optional<size_t> steps_;  // the indent of the `steps:` key
  std::optional<size_t> step_;   // the indent of the step's `- `
  size_t key_ = 0;               // the indent of the `run:` key of a block
  bool in_block_ = false;
  bool never_ = false;
  std::string run_;
  std::string text_;
};

// The commands of a `run:` text: a line that ends in a backslash goes on in
// the next.
std::vector<std::string> Commands(std::string_view runs) {
  std::vector<std::string> commands;
  commands.emplace_back();
  for (std::string_view line : absl::StrSplit(runs, '\n')) {
    bool goes_on = absl::ConsumeSuffix(&line, "\\");
    commands.back().append(line).append(" ");
    if (!goes_on) commands.emplace_back();
  }
  return commands;
}

// The tag of `command` that `rule` carries, or "".
std::string TagOfCommand(const GuestRule &rule, const std::string &command) {
  for (const auto &[tag, prefix] : CiWords(command, "--tag=")) {
    for (const std::string &own : rule.tags) {
      if (!tag.empty() && (prefix ? absl::StartsWith(own, tag) : own == tag)) {
        return tag;
      }
    }
  }
  return "";
}

// What runs the rule on its own, or "": a CI command: a `--tag=` that the test
// carries (a tag that goes on in a `${{ }}` expression is a prefix). Both
// callers ask of a manual test, and ci_test_driver leaves a manual test out
// of a listing unless the command says --include-manual: a tag runs it only
// with that.
std::string TagRunner(const GuestRule &rule, std::string_view runs) {
  for (const std::string &command : Commands(runs)) {
    if (!absl::StrContains(command, "--include-manual")) continue;
    if (std::string tag = TagOfCommand(rule, command); !tag.empty()) {
      return absl::StrCat("a CI job: --tag=", tag);
    }
  }
  return "";
}

// The cron strings of the workflow's schedule (`- cron: "..."`).
std::vector<std::string> Crons(std::string_view ci) {
  std::vector<std::string> crons;
  for (std::string_view line : absl::StrSplit(ci, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (!absl::ConsumePrefix(&line, "- cron:")) continue;
    line = absl::StripAsciiWhitespace(line);
    if (line.size() >= 2 && (line.front() == '"' || line.front() == '\'')) {
      crons.emplace_back(line.substr(1, line.size() - 2));
    }
  }
  return crons;
}

// Whether a cron string runs every day: five fields, the day of the month,
// the month and the day of the week all `*`. Any other form (a weekly one, a
// list, one this does not read) is not daily.
constexpr size_t kCronFields = 5;
constexpr size_t kDayOfMonthField = 2;
bool IsDaily(std::string_view cron) {
  std::vector<std::string_view> fields =
      absl::StrSplit(cron, ' ', absl::SkipEmpty());
  return fields.size() == kCronFields &&
         std::all_of(fields.begin() + kDayOfMonthField, fields.end(),
                     [](std::string_view field) { return field == "*"; });
}

// Whether a condition that leaves schedules out (`!=`) still holds on a
// nightly one: it does unless it names a daily cron string itself.
bool LeavesNightlyIn(std::string_view condition,
                     const std::vector<std::string> &crons) {
  return !absl::c_any_of(crons, [&](const std::string &cron) {
    return IsDaily(cron) && absl::StrContains(condition, cron);
  });
}

// Whether a condition names one of the crons as the schedule it runs on.
bool NamesSchedule(std::string_view condition, const std::string &cron) {
  return absl::StrContains(condition, absl::StrCat("github.event.schedule == '",
                                                   cron, "'")) ||
         absl::StrContains(
             condition,
             absl::StrCat("github.event.schedule == \"", cron, "\""));
}

// Whether a job whose `if:` is `condition` runs on a schedule the workflow
// has or on a push: no condition (every trigger), a condition that names one
// of the workflow's own cron strings, one that holds for a push because it is
// the other schedules it leaves out, or one that names the push. A condition
// this cannot read counts as "not run", the safe side: the test then asks for
// a runner or a row.
bool RunsOnScheduleOrPush(std::string_view condition,
                          const std::vector<std::string> &crons, bool nightly) {
  condition = absl::StripAsciiWhitespace(condition);
  if (condition.empty()) return true;
  if (IsFalse(condition)) return false;
  if (absl::StrContains(condition, "github.event_name == 'push'")) return true;
  if (absl::StrContains(condition, "github.event.schedule != ")) {
    return !nightly || LeavesNightlyIn(condition, crons);
  }
  return absl::c_any_of(crons, [&](const std::string &cron) {
    return (!nightly || IsDaily(cron)) && NamesSchedule(condition, cron);
  });
}

// A job of the workflow: its `if:` (as written, "" for none) and its lines.
struct Job {
  std::string condition;
  std::string text;
};

// The indent of a job's name under `jobs:` and of a key of the job.
constexpr size_t kJobIndent = 2;
constexpr size_t kJobKeyIndent = 4;

// A line of the `jobs:` block: a job's name starts a job; a line goes into
// the job it is under, and an `if:` at the job's key level is its condition.
void AddJobLine(std::vector<Job> &jobs, std::string_view raw) {
  size_t indent = Indent(raw);
  std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
  if (indent == kJobIndent && absl::EndsWith(line, ":")) jobs.emplace_back();
  // A line before the first job's name is not a workflow we read.
  if (jobs.empty()) return;
  jobs.back().text.append(raw).append("\n");
  if (indent == kJobKeyIndent && absl::ConsumePrefix(&line, "if:")) {
    jobs.back().condition = std::string(line);
  }
}

std::vector<Job> JobsOf(std::string_view ci) {
  std::vector<Job> jobs;
  bool in_jobs = false;
  for (std::string_view raw : absl::StrSplit(ci, '\n')) {
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') continue;
    if (Indent(raw) == 0) {
      in_jobs = line == "jobs:";
    } else if (in_jobs) {
      AddJobLine(jobs, raw);
    }
  }
  return jobs;
}

// What the jobs of the workflow that run on a schedule or a push run: the
// `run:` text of their steps. A job that only a person starts, or that names
// a schedule the workflow does not have, runs nothing here; nor does one that
// names only schedules that are not daily, when `nightly`.
std::string ScheduledRunText(std::string_view ci, bool nightly) {
  std::vector<std::string> crons = Crons(ci);
  std::string text;
  for (const Job &job : JobsOf(ci)) {
    if (RunsOnScheduleOrPush(job.condition, crons, nightly)) {
      text.append(RunText().Of(job.text));
    }
  }
  return text;
}

}  // namespace

std::string RunnerOf(const std::string &label, const GuestRule &rule,
                     std::string_view ci, const Suites &suites, bool nightly) {
  if (rule.kind == "_tlc_test") return "the history gate's formal stage";
  // Tags, labels and suites alike are looked for in the jobs a schedule or a
  // push runs, not in one only a person starts.
  std::string runs = ScheduledRunText(ci, nightly);
  if (std::string tag = TagRunner(rule, runs); !tag.empty()) return tag;
  for (const auto &[word, prefix] : CiWords(runs, "//")) {
    std::string name = absl::StrCat("//", word);
    if (name == label || (prefix && absl::StartsWith(label, name))) {
      return "a CI job that names it";
    }
  }
  // A test_suite that a job on a schedule or a push runs, and Bazel expands
  // to this test: the test is run, whatever the suite's own name.
  for (const auto &[word, prefix] : CiWords(runs, "//")) {
    auto suite = suites.find(absl::StrCat("//", word));
    if (!prefix && suite != suites.end() && suite->second.contains(label)) {
      return absl::StrCat("the suite ", suite->first,
                          " that a scheduled CI job runs");
    }
  }
  return "";
}

}  // namespace dcfs
