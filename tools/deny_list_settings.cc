// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/deny_list_settings.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "re2/re2.h"
#include "tools/banned_symbols/banned_symbols.h"

namespace dcfs {
namespace {

// The symbols that read the environment. The reason of an allow line for one
// starts with the rows of tools/approved_settings.txt it serves,
// `rows: env TZ; env LOCALTIME -- why`, or with kPassThrough.
constexpr std::array<std::string_view, 6> kEnvironment = {
    "getenv",  "secure_getenv", "__secure_getenv",
    "environ", "__environ",     "_environ"};

// The first field of each row of approved_settings.txt.
absl::btree_set<std::string> SettingRows(std::string_view settings) {
  absl::btree_set<std::string> rows;
  for (std::string_view line : absl::StrSplit(settings, '\n')) {
    std::string_view row = *absl::StrSplit(line, absl::ByAnyChar("#|")).begin();
    rows.emplace(absl::StripAsciiWhitespace(row));
  }
  return rows;
}

// What is wrong with `line`, which allows a read of the environment.
void AddRowProblems(const bedrock::AllowLine &line,
                    const absl::btree_set<std::string> &rows,
                    std::vector<std::string> &problems) {
  static const absl::NoDestructor<RE2> kRows(R"(rows:\s*(.*?)\s*--)");
  std::string_view named;
  RE2::PartialMatch(line.reason, *kRows, &named);
  std::vector<std::string_view> wanted =
      absl::StrSplit(named, ';', absl::SkipWhitespace());
  if (!line.reason.starts_with("rows:") || wanted.empty()) {
    problems.push_back(absl::StrCat(
        "allow ", line.origin, " ", line.symbol,
        " names no approved row; fix: start its reason with `rows: env NAME; "
        "... --` naming the rows of tools/approved_settings.txt it reads"));
    return;
  }
  for (std::string_view untrimmed : wanted) {
    std::string_view row = absl::StripAsciiWhitespace(untrimmed);
    if (row.starts_with("env ") && rows.contains(row)) continue;
    problems.push_back(absl::StrCat(
        "allow ", line.origin, " ", line.symbol, " names `", row,
        "`, which tools/approved_settings.txt has no row for; fix: ask russ "
        "to approve it and add its row, or remove the read"));
  }
}

}  // namespace

std::vector<std::string> SettingsProblems(const bedrock::DenyList &list,
                                          std::string_view settings) {
  absl::btree_set<std::string> rows = SettingRows(settings);
  std::vector<std::string> problems;
  for (const bedrock::AllowLine &line : list.allows) {
    if (!absl::c_linear_search(kEnvironment, line.symbol)) continue;
    if (line.reason.starts_with(kPassThrough)) continue;
    AddRowProblems(line, rows, problems);
  }
  absl::btree_set<std::string_view> classes;
  for (const bedrock::InputLine &line : list.inputs) {
    classes.insert(line.input_class);
  }
  for (std::string_view input_class : classes) {
    if (rows.contains(absl::StrCat("class ", input_class))) continue;
    problems.push_back(absl::StrCat(
        "input class ", input_class,
        " has no class row in tools/approved_settings.txt; fix: add `class ",
        input_class,
        " | russ, DATE (quote) | what` with russ's words, or drop its input "
        "lines"));
  }
  return problems;
}

}  // namespace dcfs
