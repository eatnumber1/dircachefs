// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/kill_rules.h"

#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/process_table.h"
#include "tools/agents/shell_command.h"

namespace dcfs {
namespace {

using Words = std::span<const std::string>;

constexpr Rule kKillOnlyYourOwn("docs/rules/process/kill-only-your-own.md");
constexpr Rule kNoPkillSelf("docs/rules/agents/no-pkill-self.md");

// What /proc keeps of a name: TASK_COMM_LEN less the NUL at its end.
constexpr size_t kNameLength = 15;

// What a command signals.
struct Targets {
  std::vector<pid_t> pids = {};
  std::vector<ProcessPattern> patterns = {};
};

// Reads the options of kill, and removes them from `arguments`. True if it
// signals nothing: it lists the signals, or its signal, the last it is given,
// is 0.
absl::StatusOr<bool> ReadKillOptions(Words &arguments) {
  static const absl::NoDestructor<RE2> kNumber("-[0-9]+");
  bool has_signal = false;
  bool is_zero = false;
  while (!arguments.empty() && arguments.front().starts_with('-')) {
    std::string option = arguments.front();
    if (IsOneOf(option, {"-l", "-L", "--list", "-t", "--table"})) return true;
    if (option != "--" && has_signal && RE2::FullMatch(option, *kNumber)) {
      return InvalidArgumentErrorBuilder()
             << "`" << option << "` names a process group";
    }
    arguments = arguments.subspan(1);
    if (option == "--") break;
    has_signal = true;
    is_zero = option == "-0";
    if (IsOneOf(option, {"-s", "-n", "--signal"}) && !arguments.empty()) {
      is_zero = arguments.front() == "0";
      arguments = arguments.subspan(1);
    }
  }
  return is_zero;
}

absl::StatusOr<Targets> TargetsOfKill(Words arguments) {
  Targets targets;
  ASSIGN_OR_RETURN(bool signals_nothing, ReadKillOptions(arguments));
  if (signals_nothing) return targets;
  for (const std::string &argument : arguments) {
    if (argument.starts_with('%')) continue;  // a job of this shell
    pid_t pid = 0;
    // Bash reads no option after the first process.
    if (!absl::SimpleAtoi(argument, &pid) || pid <= 0) {
      return InvalidArgumentErrorBuilder()
             << "`" << argument
             << "` is no process ID (a variable, a command substitution or a "
                "process group)";
    }
    targets.pids.push_back(pid);
  }
  return targets;
}

// Whether `pattern` has a backslash in a bracket expression.
bool HasBackslashInBracket(std::string_view pattern) {
  size_t at = 0;
  while (at < pattern.size()) {
    char c = pattern[at++];
    if (c == '\\') ++at;
    if (c != '[') continue;
    size_t inside = at;
    if (pattern.substr(inside).starts_with('^')) ++inside;
    // A bracket that is first is a member.
    if (pattern.substr(inside).starts_with(']')) ++inside;
    size_t end = std::min(pattern.find(']', inside), pattern.size());
    if (absl::StrContains(pattern.substr(at, end - at), '\\')) return true;
    at = end + 1;
  }
  return false;
}

// OK if RE2 reads `pattern` as the extended regular expression that pkill and
// killall read.
absl::Status CheckReadsAlike(std::string_view pattern) {
  // A backslash before what is no punctuation, and `[:`, `[=` and `[.`.
  static const absl::NoDestructor<RE2> kOther(
      R"(\\[^.\[\](){}*+?|^$\\/\- ]|\[[:=.])");
  if (RE2::PartialMatch(pattern, *kOther) || HasBackslashInBracket(pattern)) {
    return InvalidArgumentErrorBuilder()
           << "`" << pattern
           << "` has extended-regular-expression syntax that the guard reads "
              "otherwise (a word boundary, a bracket class or a backslash in "
              "a bracket)";
  }
  if (!RE2(pattern, RE2::Quiet).ok()) {
    return InvalidArgumentErrorBuilder()
           << "its pattern is no regular expression";
  }
  return absl::OkStatus();
}

// The options and patterns of a pkill or killall.
class PatternArguments {
 public:
  explicit PatternArguments(bool is_killall)
      : is_killall_(is_killall), is_expression_(!is_killall) {}

  absl::Status Read(Words arguments) {
    static const absl::NoDestructor<RE2> kSignal(
        "-(?:[0-9]+|SIG[A-Z0-9+]+|[A-Z][A-Z0-9+]+)");
    if (!arguments.empty() && RE2::FullMatch(arguments.front(), *kSignal)) {
      arguments = arguments.subspan(1);
    }
    while (!arguments.empty()) {
      const std::string &argument = arguments.front();
      arguments = arguments.subspan(1);
      if (argument == "--") break;
      bool takes_next = false;
      if (argument.starts_with("--")) {
        ASSIGN_OR_RETURN(takes_next, ReadLong(argument));
      } else if (argument.starts_with('-') && argument.size() > 1) {
        ASSIGN_OR_RETURN(takes_next, ReadCluster(argument));
      } else {
        patterns_.push_back(argument);
      }
      if (takes_next && !arguments.empty()) arguments = arguments.subspan(1);
    }
    patterns_.insert(patterns_.end(), arguments.begin(), arguments.end());
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<ProcessPattern>> Patterns() const {
    if (patterns_.empty()) {
      return InvalidArgumentErrorBuilder() << "it names no pattern";
    }
    std::vector<ProcessPattern> patterns;
    for (const std::string &pattern : patterns_) {
      ASSIGN_OR_RETURN(patterns.emplace_back(), PatternOf(pattern));
      if (!is_killall_) break;  // pkill takes one
    }
    return patterns;
  }

 private:
  // Reads an option. True if its value is the next word.
  absl::StatusOr<bool> ReadLong(std::string_view argument) {
    std::string_view option = argument.substr(0, argument.find('='));
    if (is_killall_ && option == "--regexp") {
      is_expression_ = true;
    } else if (option == "--full") {
      is_full_ = true;
    } else if (option == "--exact") {
      is_exact_ = true;
    } else if (option == "--ignore-case") {
      ignores_case_ = true;
    } else if (!IsOneOf(option,
                        {"--echo", "--list-name", "--list-full", "--signal"})) {
      return SelectsByMore(argument);
    }
    return argument == "--signal";
  }

  // Reads the short options of one word. True if the value of the last is the
  // next word.
  absl::StatusOr<bool> ReadCluster(std::string_view argument) {
    std::string_view plain = is_killall_ ? "eIiqvwlrV" : "fxiel";
    for (size_t at = 1; at < argument.size(); ++at) {
      char letter = argument[at];
      if (is_killall_ && letter == 's') return at + 1 == argument.size();
      if (!absl::StrContains(plain, letter)) {
        return SelectsByMore(absl::StrCat("-", argument.substr(at, 1)));
      }
      is_full_ |= letter == 'f';
      is_exact_ |= letter == 'x';
      // The -i of killall asks before each signal.
      ignores_case_ |= letter == (is_killall_ ? 'I' : 'i');
      is_expression_ |= letter == 'r';
    }
    return false;
  }

  static absl::Status SelectsByMore(std::string_view option) {
    return InvalidArgumentErrorBuilder()
           << "`" << option << "` selects processes by more than a name";
  }

  absl::StatusOr<ProcessPattern> PatternOf(std::string_view pattern) const {
    if (is_killall_ && absl::StrContains(pattern, '/')) {
      return InvalidArgumentErrorBuilder()
             << "`" << pattern << "` names a file, which the guard does not "
             << "compare with the files that processes run";
    }
    ProcessPattern read = {.pattern = std::string(pattern),
                           .full = is_full_,
                           .exact = is_exact_,
                           .ignores_case = ignores_case_};
    if (is_expression_) {
      RETURN_IF_ERROR(CheckReadsAlike(pattern));
    } else {
      read.pattern = RE2::QuoteMeta(pattern.substr(0, kNameLength));
    }
    // killall compares a whole name, and searches for an expression.
    if (is_killall_) read.exact = !is_expression_;
    return read;
  }

  bool is_killall_;
  bool is_expression_;
  bool is_full_ = false;
  bool is_exact_ = false;
  bool ignores_case_ = false;
  std::vector<std::string> patterns_;
};

absl::StatusOr<Targets> TargetsOf(Words words) {
  std::string_view name = ProgramName(words.front());
  Words arguments = words.subspan(1);
  if (name == "kill") return TargetsOfKill(arguments);
  PatternArguments read(/*is_killall=*/name == "killall");
  RETURN_IF_ERROR(read.Read(arguments));
  Targets targets;
  ASSIGN_OR_RETURN(targets.patterns, read.Patterns());
  return targets;
}

// The foreign processes that `targets` signals, each as `PID (NAME, owner
// WHO)`.
absl::StatusOr<std::vector<std::string>> ForeignOf(
    const Targets &targets, const AgentCheckout &checkout,
    const ProcessTable &processes, std::vector<std::string> &notes) {
  absl::btree_set<pid_t> pids(targets.pids.begin(), targets.pids.end());
  for (const ProcessPattern &pattern : targets.patterns) {
    ASSIGN_OR_RETURN(std::vector<pid_t> matching, processes.Matching(pattern));
    pids.insert(matching.begin(), matching.end());
  }
  std::vector<std::string> foreign;
  for (pid_t pid : pids) {
    ASSIGN_OR_RETURN(bool is_callers, processes.IsCallers(pid));
    if (is_callers) continue;
    ASSIGN_OR_RETURN(std::string directory,
                     processes.OwningDirectory(pid, checkout.main));
    if (IsInOwn(checkout, directory)) continue;
    ASSIGN_OR_RETURN(std::string name, processes.Name(pid));
    std::string who = absl::StrCat(pid, " (", name, ", owner ",
                                   OwnerOf(checkout, directory), ")");
    ASSIGN_OR_RETURN(std::optional<std::string> orphan,
                     processes.WhyOrphan(pid, directory));
    if (orphan.has_value()) {
      notes.push_back(absl::StrCat(
          "orphan: kill allowed for ", who, ": ", *orphan,
          ", and no agent is alive above it, in its session or in its lane."));
    } else {
      foreign.push_back(std::move(who));
    }
  }
  return foreign;
}

std::optional<Refusal> CheckOneKill(const RunCommand &command,
                                    const AgentCheckout &checkout,
                                    const ProcessTable &processes,
                                    std::vector<std::string> &notes) {
  constexpr std::string_view kStopYourOwn =
      "stop only a process that your agent started, or one whose working "
      "directory (`ls -l /proc/PID/cwd`) is in your own lane; leave another "
      "to its owner";
  Phrase name_the_pids("name the processes by plain PIDs, once you know whose ",
                       "they are: ", kStopYourOwn);
  if (!command.completed_by.empty()) {
    return Refusal(Phrase("`", command.completed_by,
                          "` cannot be checked: it reads from its input what "
                          "it signals"),
                   name_the_pids, kKillOnlyYourOwn);
  }
  std::string text = absl::StrJoin(command.words, " ");
  absl::StatusOr<Targets> targets = TargetsOf(command.words);
  if (!targets.ok()) {
    return Refusal(Phrase("`", text, "` cannot be checked: ",
                          targets.status().ToString(
                              absl::StatusToStringMode::kWithNoExtraData)),
                   name_the_pids, kKillOnlyYourOwn);
  }
  absl::StatusOr<std::vector<std::string>> foreign =
      ForeignOf(*targets, checkout, processes, notes);
  if (!foreign.ok()) {
    return Refusal(Phrase("`", text, "` cannot be checked: ",
                          foreign.status().ToString(
                              absl::StatusToStringMode::kWithNoExtraData)),
                   Phrase("take a process that cannot be read for another's: ",
                          kStopYourOwn),
                   kKillOnlyYourOwn);
  }
  if (foreign->empty()) return std::nullopt;
  return Refusal(
      Phrase("`", text, "` signals ", absl::StrJoin(*foreign, ", "),
             ", which your agent did not start and which is not in your lane"),
      Phrase("leave it to its owner: ", kStopYourOwn), kKillOnlyYourOwn);
}

// What a pgrep or pkill searches for in the command lines.
struct SelfSearch {
  bool is_full = false;
  bool is_exact = false;
  bool ignores_case = false;
  std::optional<std::string> pattern = std::nullopt;
};

// Reads the options of one word. True if the value of the last is the next
// word.
bool ReadSearchOption(std::string_view argument, SelfSearch &search) {
  if (argument.starts_with("--")) {
    search.is_full |= argument == "--full";
    search.is_exact |= argument == "--exact";
    search.ignores_case |= argument == "--ignore-case";
    return IsOneOf(
        argument,
        {"--euid", "--uid", "--group", "--pgroup", "--parent", "--session",
         "--terminal", "--pidfile", "--delimiter", "--runstates", "--older",
         "--signal", "--nslist", "--ns", "--cgroup"});
  }
  for (size_t at = 1; at < argument.size(); ++at) {
    char letter = argument[at];
    if (absl::StrContains("dFgGPstuUrON", letter)) {
      return at + 1 == argument.size();
    }
    search.is_full |= letter == 'f';
    search.is_exact |= letter == 'x';
    search.ignores_case |= letter == 'i';
  }
  return false;
}

SelfSearch SearchOf(Words arguments) {
  SelfSearch search;
  bool reads_options = true;
  while (!arguments.empty()) {
    const std::string &argument = arguments.front();
    arguments = arguments.subspan(1);
    if (reads_options && argument == "--") {
      reads_options = false;
    } else if (reads_options && argument.starts_with('-') &&
               argument.size() > 1) {
      if (ReadSearchOption(argument, search) && !arguments.empty()) {
        arguments = arguments.subspan(1);
      }
    } else if (!search.pattern.has_value()) {
      search.pattern = argument;
    }
  }
  return search;
}

}  // namespace

std::optional<Refusal> CheckKill(std::span<const RunCommand> commands,
                                 const AgentCheckout &checkout,
                                 const ProcessTable &processes,
                                 std::vector<std::string> &notes) {
  for (const RunCommand &command : commands) {
    std::string_view name = ProgramName(command.words.front());
    if (!IsOneOf(name, {"kill", "pkill", "killall"})) continue;
    std::optional<Refusal> refusal =
        CheckOneKill(command, checkout, processes, notes);
    if (refusal.has_value()) return refusal;
  }
  return std::nullopt;
}

std::optional<Refusal> CheckMatchesItself(std::span<const std::string> words,
                                          std::string_view text) {
  SelfSearch search = SearchOf(words.subspan(1));
  if (!search.is_full || search.is_exact || !search.pattern.has_value()) {
    return std::nullopt;
  }
  RE2::Options options(RE2::Quiet);
  options.set_case_sensitive(!search.ignores_case);
  RE2 pattern(*search.pattern, options);
  if (!pattern.ok() || !RE2::PartialMatch(text, pattern)) return std::nullopt;
  return Refusal(
      Phrase("`", ProgramName(words.front()), " -f ", *search.pattern,
             "` matches your own command line, so it finds, and pkill ends, "
             "your own shell"),
      Phrase("anchor the pattern, as in `pgrep -f '^bazel\\(name\\)'`, or "
             "signal a process by its PID"),
      kNoPkillSelf);
}

}  // namespace dcfs
