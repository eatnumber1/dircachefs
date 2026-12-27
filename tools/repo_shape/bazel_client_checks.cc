// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/bazel_client_checks.h"

#include <array>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/refusal.h"
#include "tools/repo_shape/shell_text.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr Literal kClients = "tools/repo_shape_bazel_clients.txt";
constexpr Rule kGateRule("docs/rules/process/parallelism-and-budget.md");

// The commands that `bazel help` lists.
constexpr std::array<std::string_view, 20> kCommands = {
    "aquery", "build",    "canonicalize-flags",
    "clean",  "coverage", "cquery",
    "dump",   "fetch",    "help",
    "info",   "license",  "mobile-install",
    "mod",    "query",    "print_action",
    "run",    "shutdown", "test",
    "vendor", "version"};

// The startup options whose value may be the next word, from
// `bazel help startup_options` of Bazel 9.2.0. The gate refuses that form; here
// it is read, so that the call behind it is seen.
constexpr std::array<std::string_view, 15> kOptionsWithValue = {
    "--bazelrc",
    "--connect_timeout_secs",
    "--digest_function",
    "--experimental_cgroup_parent",
    "--extra_classpath",
    "--failure_detail_out",
    "--host_jvm_args",
    "--io_nice_level",
    "--local_startup_timeout_secs",
    "--macos_qos_class",
    "--max_idle_secs",
    "--output_base",
    "--output_user_root",
    "--server_javabase",
    "--server_jvm_out"};

// The words that stand before the program of a command.
constexpr std::array<std::string_view, 17> kBeforeTheProgram = {
    "if",   "then", "do",   "else",    "elif", "while", "until", "!",   "{",
    "exec", "time", "sudo", "command", "env",  "nohup", "-",     "run:"};

bool EndsWithOneOf(std::string_view path,
                   std::initializer_list<std::string_view> suffixes) {
  return absl::c_any_of(suffixes, [path](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

bool IsShell(std::string_view path) {
  return EndsWithOneOf(path, {".sh", ".bash", ".yml", ".yaml"});
}

bool IsRead(std::string_view path) {
  static const absl::NoDestructor<RE2> kTest(R"(_test\.[a-z]+$)");
  return IsBelowOneOf(path, {{"tools/", ".github/", "test/", "bench/"}}) &&
         (IsShell(path) || IsCxxFile(path) || path.ends_with(".py")) &&
         !RE2::PartialMatch(path, *kTest);
}

// The command of Bazel that the simple command `words` runs, or empty.
std::string_view CommandOf(const std::vector<std::string> &words) {
  static const absl::NoDestructor<RE2> kAssignment(R"(^[A-Za-z_]\w*=)");
  auto word = absl::c_find_if_not(words, [](std::string_view before) {
    return absl::c_linear_search(kBeforeTheProgram, before) ||
           RE2::PartialMatch(before, *kAssignment);
  });
  if (word == words.end() || (*word != "bazel" && *word != "bazelisk")) {
    return "";
  }
  bool is_value = false;
  for (++word; word != words.end(); ++word) {
    if (is_value) {
      is_value = false;
    } else if (word->starts_with('-')) {
      is_value = absl::c_linear_search(kOptionsWithValue, *word);
    } else {
      return absl::c_linear_search(kCommands, *word) ? *word
                                                     : std::string_view();
    }
  }
  return "";
}

// The commands of the lists of arguments in `line` that `list` finds, "..." for
// one that the line does not say.
std::vector<std::string> CommandsOfLists(std::string_view line,
                                         const RE2 &list) {
  std::vector<std::string> commands;
  std::string written;  // behind the program written out
  std::string named;    // behind a name
  while (RE2::FindAndConsume(&line, list, &written, &named)) {
    const std::string &command = written.empty() ? named : written;
    bool is_known = absl::c_linear_search(kCommands, command);
    commands.push_back(is_known ? command : "...");
  }
  return commands;
}

// The commands of Bazel that `line` of the file `path` runs.
std::vector<std::string> CommandsOfLine(std::string_view path,
                                        std::string_view line) {
  // `["bazel", "build"]`, `["bazel", *args]`, `["bazel"] + args`, and behind
  // a name only `[bazel_bin, "run"]`.
  static const absl::NoDestructor<RE2> kPythonList(
      R"(\[\s*(?:["']bazel(?:isk)?["']\s*(?:,|\]\s*\+))"
      R"((?:\s*["']([\w-]+)["'])?|[\w.]*bazel\w*\s*,\s*["']([\w-]+)["']))");
  static const absl::NoDestructor<RE2> kCxxList(
      R"re(\{\s*(?:"bazel(?:isk)?"\s*,(?:\s*"([\w-]+)")?)re"
      R"re(|[\w.]*bazel\w*\s*,\s*"([\w-]+)"))re");
  std::string_view code = absl::StripLeadingAsciiWhitespace(line);
  if (path.ends_with(".py")) {
    if (code.starts_with('#')) return {};
    return CommandsOfLists(line, *kPythonList);
  }
  if (IsCxxFile(path)) {
    if (code.starts_with("//") || code.starts_with('*') ||
        code.starts_with("/*")) {
      return {};
    }
    return CommandsOfLists(line, *kCxxList);
  }
  std::vector<std::string> commands;
  for (const std::vector<std::string> &words : SimpleCommands(line)) {
    std::string_view command = CommandOf(words);
    if (!command.empty()) commands.emplace_back(command);
  }
  return commands;
}

template <typename... Rest>
Refusal OfTheList(const Phrase &fix, Literal what, const Rest &...rest) {
  return Refusal(Phrase::About(kClients.view(), what, rest...), fix, kGateRule);
}

// The files that the list has with a reason. Adds what is wrong with its rows
// to `refusals`.
absl::btree_set<std::string> ListedClients(std::string_view list,
                                           std::vector<Refusal> &refusals) {
  constexpr size_t kReasonWords = 4;
  absl::btree_set<std::string> listed;
  for (std::string_view line : TextLines(list)) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::pair<std::string_view, std::string_view> row =
        absl::StrSplit(line, absl::MaxSplits('|', 1));
    std::string path(absl::StripAsciiWhitespace(row.first));
    std::vector<std::string_view> reason =
        absl::StrSplit(row.second, ' ', absl::SkipWhitespace());
    if (listed.contains(path)) {
      refusals.push_back(OfTheList(Phrase("keep one row for each file"),
                                   "lists ", path, " twice"));
    } else if (reason.size() < kReasonWords) {
      refusals.push_back(OfTheList(
          Phrase("say behind the `|` why it runs Bazel outside the gate"),
          "has a row for ", path, " without a reason of four words or more"));
    } else {
      listed.insert(path);
    }
  }
  return listed;
}

// Refuses each file of `listed` that is none of `clients`.
void RefuseStaleRows(const SourceTree &tree,
                     const absl::btree_set<std::string> &listed,
                     const absl::btree_set<std::string> &clients,
                     std::vector<Refusal> &refusals) {
  for (const std::string &path : listed) {
    if (clients.contains(path)) continue;
    refusals.push_back(OfTheList(
        Phrase("take its row off"), "lists ", path, ", which ",
        tree.IsFile(path) ? "runs no Bazel outside the gate (the list only "
                            "shrinks)"
                          : "does not exist"));
  }
}

}  // namespace

std::vector<Refusal> BazelThroughTheGate(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  if (!tree.IsFile(kClients.view())) {
    refusals.push_back(
        OfTheList(Phrase("restore the list"),
                  "is missing, so no file is known to run Bazel outside the "
                  "gate"));
    return refusals;
  }
  absl::btree_set<std::string> listed =
      ListedClients(tree.Text(kClients.view()).value_or(""), refusals);
  absl::btree_set<std::string> clients;
  for (const auto &[path, text] : FilesOf(tree, IsRead)) {
    int number = 0;
    for (std::string_view line : TextLines(text)) {
      ++number;
      for (const std::string &command : CommandsOfLine(path, line)) {
        clients.insert(path);
        if (listed.contains(path)) continue;
        refusals.emplace_back(
            Phrase::About(absl::StrCat(path, ":", number), "runs `bazel ",
                          command, "` outside the gate"),
            Phrase("put `python3 -I tools/agents/bazel_gate.py` before it, or "
                   "list the file in ",
                   kClients.view(), " with the reason that it needs no gate"),
            kGateRule);
      }
    }
  }
  RefuseStaleRows(tree, listed, clients, refusals);
  return refusals;
}

}  // namespace dcfs
