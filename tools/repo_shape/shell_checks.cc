// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/shell_checks.h"

#include <array>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/shell_text.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr std::string_view kQemu = "test/qemu/";
constexpr std::string_view kGuest = "test/qemu/guest/";
constexpr std::string_view kQemuBuild = "test/qemu/BUILD.bazel";
constexpr std::string_view kLimitations = "docs/limitations.md";
constexpr Literal kGuestShellList = "tools/repo_shape_guest_shell.txt";
constexpr Literal kShellFilesList = "tools/repo_shape_shell_files.txt";
constexpr Rule kCppOverShell("docs/rules/style/cpp-over-shell.md");
constexpr Rule kThinGlue("docs/rules/style/new-guest-script-thin-glue.md");

// The scripts of the guest that no test names: the library, the guest's init,
// the library of init's, and the two that init and the systemd guest's unit
// run.
constexpr std::array<std::string_view, 5> kNotTests = {
    "lib.sh", "init", "ramdisk_lib.sh", "systemd_install.sh", "systemd_run.sh"};

// Markdown shows a shebang as documentation, and the notes that are data quote
// one.
constexpr std::array<std::string_view, 3> kShebangQuoters = {".md", ".jsonl",
                                                             ".tsv"};

constexpr std::array<std::string_view, 3> kShellSuffixes = {".sh", ".sh.tpl",
                                                            ".bash"};

bool EndsWithOneOf(std::string_view path, const auto &suffixes) {
  return absl::c_any_of(suffixes, [path](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

std::string_view FirstLine(std::string_view text) {
  return text.substr(0, text.find('\n'));
}

// The paths of the files directly in test/qemu/guest that end in .sh.
std::vector<std::string> GuestScripts(const SourceTree &tree) {
  std::vector<std::string> scripts;
  for (const auto &[path, text] : tree.files()) {
    if (path.starts_with(kGuest) && path.ends_with(".sh") &&
        !absl::StrContains(std::string_view(path).substr(kGuest.size()), '/')) {
      scripts.push_back(path);
    }
  }
  return scripts;
}

struct ShellFile {
  std::string path;
  std::string_view text;
};

// The shell files below test/qemu: those named .sh, and those whose first line
// is a shell's shebang, such as the guest's init.
std::vector<ShellFile> QemuShellFiles(const SourceTree &tree) {
  std::vector<ShellFile> files;
  for (const auto &[path, unused] : tree.files()) {
    if (!path.starts_with(kQemu)) continue;
    std::optional<std::string_view> text = tree.Text(path);
    if (!text.has_value()) continue;
    if (path.ends_with(".sh") || IsShellShebang(FirstLine(*text))) {
      files.push_back({.path = path, .text = *text});
    }
  }
  return files;
}

// Compares the shell files' counts by `count_in` with the list of `breach`.
std::vector<Refusal> CompareShellCounts(
    const SourceTree &tree, absl::FunctionRef<int(std::string_view)> count_in,
    const CountedBreach &breach) {
  FileCounts counts;
  for (const ShellFile &file : QemuShellFiles(tree)) {
    int count = count_in(file.text);
    if (count > 0) counts[file.path] = count;
  }
  return CompareCounts(tree, counts, breach);
}

// Refuses each path of `found` that the list does not have, with `added` and
// `fix`, and each that the list has and `found` has not.
std::vector<Refusal> CompareShellLists(
    const absl::btree_set<std::string> &found,
    const absl::btree_set<std::string> &listed, Literal list, Literal added,
    Literal fix) {
  std::vector<Refusal> refusals;
  for (const std::string &path : found) {
    if (listed.contains(path)) continue;
    refusals.emplace_back(Phrase::About(path, added, " (the list ", list.view(),
                                        " does not grow)"),
                          Phrase(fix), kCppOverShell);
  }
  for (const std::string &path : listed) {
    if (found.contains(path)) continue;
    refusals.emplace_back(Phrase::About(list.view(), "lists ", path,
                                        ", which is gone (the list only "
                                        "shrinks)"),
                          Phrase("take that line off"), kCppOverShell);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> GuestScriptsUsed(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kGuestScript(
      R"re(guest_script\s*=\s*"guest/([^"]+\.sh)")re");
  static const absl::NoDestructor<RE2> kSourced(
      R"re((?m)^\s*\.\s+"\$\(dirname "\$0"\)/([\w.]+\.sh)")re");
  // A name in the BUILD file may be a template: `%s` stands for a word.
  std::vector<std::string> used;
  std::string_view build = tree.Text(kQemuBuild).value_or("");
  std::string name;
  while (RE2::FindAndConsume(&build, *kGuestScript, &name)) {
    used.push_back(
        absl::StrReplaceAll(RE2::QuoteMeta(name), {{"\\%s", "[a-z0-9_]+"}}));
  }
  std::vector<std::string> scripts = GuestScripts(tree);
  for (const std::string &path : scripts) {
    std::string_view text = tree.Text(path).value_or("");
    while (RE2::FindAndConsume(&text, *kSourced, &name)) {
      used.push_back(RE2::QuoteMeta(name));
    }
  }
  std::vector<Refusal> refusals;
  for (const std::string &path : scripts) {
    std::string_view script = BaseName(path);
    if (absl::c_contains(kNotTests, script) ||
        absl::c_any_of(used, [script](const std::string &pattern) {
          return RE2::FullMatch(script, pattern);
        })) {
      continue;
    }
    refusals.emplace_back(
        Phrase::About(path,
                      "is used by no test in test/qemu/BUILD.bazel (a "
                      "guest_script, or a library another guest script "
                      "sources)"),
        Phrase("make it a guest_script of a test, source it from a guest "
               "script, or delete it"),
        Rule("docs/rules/style/guest-scripts-used.md"));
  }
  return refusals;
}

std::vector<Refusal> GuestSleeps(const SourceTree &tree) {
  FileCounts sleeps;
  std::vector<std::string> scripts = GuestScripts(tree);
  scripts.push_back(absl::StrCat(kGuest, "init"));
  for (const std::string &path : scripts) {
    int count = CountSleeps(tree.Text(path).value_or(""));
    if (count > 0) sleeps[path] = count;
  }
  return CompareCounts(
      tree, sleeps,
      {.list = "tools/repo_shape_sleeps.txt",
       .what = "bare sleep(s)",
       .fix = "wait on the event (a pidfd, a lock, a blocking read on a fifo, "
              "`wait`), not on a timer",
       .rule = Rule("docs/rules/style/no-timers.md")});
}

std::vector<Refusal> NoNewGuestShell(const SourceTree &tree) {
  absl::btree_set<std::string> found;
  for (const auto &[path, text] : tree.files()) {
    if (path.starts_with(kQemu) && path.ends_with(".sh")) found.insert(path);
  }
  return CompareShellLists(
      found, ListedLines(tree, kGuestShellList.view()), kGuestShellList,
      "is new shell under test/qemu/",
      "write the test in C++ with the helpers of test/qemu/guest/guest.h");
}

std::vector<Refusal> GuestShellLines(const SourceTree &tree) {
  return CompareShellCounts(
      tree, CountShellCodeLines,
      {.list = "tools/repo_shape_guest_shell_lines.txt",
       .what = "shell code line(s)",
       .fix = "write the new logic in C++ (a qemu_cc_test or the helpers of "
              "test/qemu/guest/guest.h), not in the script; the shell of "
              "test/qemu/ only shrinks",
       .rule = kThinGlue});
}

std::vector<Refusal> ShellAbsentDefaults(const SourceTree &tree) {
  return CompareShellCounts(
      tree, CountAbsentDefaults,
      {.list = "tools/repo_shape_shell_absent_defaults.txt",
       .what = "default(s) for an absent value",
       .fix = "let the script fail when the value is absent (`testutil count "
              "FILE KEY || exit 1` for a counter of the daemon)",
       .rule = Rule("docs/rules/style/failure-handled.md")});
}

std::vector<Refusal> NewGuestScriptThinGlue(const SourceTree &tree) {
  absl::btree_set<std::string> listed =
      ListedLines(tree, kGuestShellList.view());
  std::vector<Refusal> refusals;
  for (const ShellFile &file : QemuShellFiles(tree)) {
    if (!file.path.starts_with(kGuest) || listed.contains(file.path) ||
        absl::c_contains(kNotTests, BaseName(file.path))) {
      continue;
    }
    auto refuse = [&file, &refusals](Literal what, Literal fix) {
      refusals.emplace_back(
          Phrase::About(file.path, what,
                        " (a new guest script is thin glue: it sources "
                        "lib.sh, defines no functions and ends by running one "
                        "C++ binary)"),
          Phrase(fix), kThinGlue);
    };
    if (!SourcesLibSh(file.text)) {
      refuse("does not source lib.sh", "source lib.sh and use its helpers");
    }
    if (DefinesFunction(file.text)) {
      refuse("defines a function",
             "move the function into lib.sh, or write the test in C++");
    }
    if (!EndsByRunningOneBinary(file.text)) {
      refuse("does not end by running one binary",
             "end the script by running one C++ binary (exec /bin/<the "
             "test>)");
    }
  }
  return refusals;
}

std::vector<Refusal> DisabledChecksListed(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kDisabled(
      R"((?m)^[ \t]*disabled[ \t]+([\w.-]+))");
  absl::btree_set<std::string> names;
  for (const std::string &path : GuestScripts(tree)) {
    std::string_view text = tree.Text(path).value_or("");
    std::string name;
    while (RE2::FindAndConsume(&text, *kDisabled, &name)) names.insert(name);
  }
  std::string_view page = tree.Text(kLimitations).value_or("");
  std::vector<Refusal> refusals;
  for (const std::string &name : names) {
    if (absl::StrContains(page, name)) continue;
    refusals.emplace_back(
        Phrase::About(kLimitations, "does not name DISABLED_", name,
                      " (test/qemu/guest)"),
        Phrase("name DISABLED_", name, " under the limitation it is of"),
        Rule("docs/rules/style/disabled-checks-listed.md"));
  }
  return refusals;
}

std::vector<Refusal> ShellInTheTree(const SourceTree &tree) {
  if (!tree.Text(kShellFilesList.view()).has_value()) {
    return {Refusal(Phrase::About(kShellFilesList.view(),
                                  "is missing, so the shell in the tree was "
                                  "not checked"),
                    Phrase("restore it from git (the list only shrinks)"),
                    kCppOverShell)};
  }
  absl::btree_set<std::string> shell_files;
  FileCounts literals;
  for (const auto &[path, unused] : tree.files()) {
    if (EndsWithOneOf(path, kShebangQuoters)) continue;
    std::optional<std::string_view> text = tree.Text(path);
    if (!text.has_value()) continue;
    bool own_shebang = IsShellShebang(FirstLine(*text));
    if (!path.starts_with(kQemu) &&
        (own_shebang || EndsWithOneOf(path, kShellSuffixes))) {
      shell_files.insert(path);
    }
    // The first line of a shell file is its shebang, not text that it holds.
    if (own_shebang) text->remove_prefix(FirstLine(*text).size());
    int count = CountShebangLiterals(*text);
    if (count > 0) literals[path] = count;
  }
  std::vector<Refusal> refusals = CompareShellLists(
      shell_files, ListedLines(tree, kShellFilesList.view()), kShellFilesList,
      "is a new shell file", "write it in C++ (a cc_binary or cc_test)");
  absl::c_move(
      CompareCounts(
          tree, literals,
          {.list = "tools/repo_shape_shell_shebangs.txt",
           .what = "shell shebang literal(s)",
           .fix = "write it in C++ (a script held in a string is shell all the "
                  "same)",
           .rule = kCppOverShell}),
      std::back_inserter(refusals));
  return refusals;
}

}  // namespace dcfs
