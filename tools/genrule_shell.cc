// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/genrule_shell.h"

#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/shell_statement.h"

namespace dcfs {
namespace {

// A `cmd` of the XML as the shell gets it: `$$` is a dollar there.
std::string ShellOf(std::string_view cmd) {
  std::string text = absl::StrReplaceAll(cmd, {{"&quot;", "\""},
                                               {"&apos;", "'"},
                                               {"&#39;", "'"},
                                               {"&lt;", "<"},
                                               {"&gt;", ">"},
                                               {"&#10;", "\n"},
                                               {"&#9;", "\t"},
                                               {"&amp;", "&"}});
  return absl::StrReplaceAll(text, {{"$$", "$"}});
}

// What the list calls the genrule `label`, made by `macro` or by none.
std::string NameOf(const std::string &label, const std::string &macro) {
  if (macro.empty()) return label;
  return absl::StrCat(label.substr(0, label.find(':')), "|", macro);
}

}  // namespace

absl::btree_set<std::string> GenrulesOfSeveralStatements(
    std::string_view graph) {
  static const absl::NoDestructor<RE2> kGenrule(
      R"re(<rule class="genrule".* name="([^"]*)")re");
  static const absl::NoDestructor<RE2> kString(
      R"re(<string name="(cmd|cmd_bash|generator_function)" value="([^"]*)")re");
  absl::btree_set<std::string> found;
  bool in_genrule = false;
  std::string label;
  std::string macro;
  bool is_one_statement = true;
  for (std::string_view line : absl::StrSplit(graph, '\n')) {
    std::string name;
    std::string value;
    if (RE2::PartialMatch(line, *kGenrule, &label)) {
      in_genrule = true;
      macro.clear();
      is_one_statement = true;
    } else if (!in_genrule) {
      continue;
    } else if (RE2::PartialMatch(line, *kString, &name, &value)) {
      if (name == "generator_function") {
        macro = value;
      } else if (!IsOneShellStatement(ShellOf(value))) {
        is_one_statement = false;
      }
    } else if (absl::StrContains(line, "</rule>")) {
      if (!is_one_statement) found.insert(NameOf(label, macro));
      in_genrule = false;
    }
  }
  return found;
}

int RunShellCalls(std::string_view bzl) {
  static const absl::NoDestructor<RE2> kCall(R"(\.run_shell\()");
  int calls = 0;
  while (RE2::FindAndConsume(&bzl, *kCall)) ++calls;
  return calls;
}

}  // namespace dcfs
