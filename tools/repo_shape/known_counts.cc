// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/known_counts.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"

namespace dcfs {
namespace {

int CountOf(const FileCounts &counts, std::string_view path) {
  auto it = counts.find(path);
  return it == counts.end() ? 0 : it->second;
}

// The path and the count of a line of a list, or nullopt if it has no count.
std::optional<std::pair<std::string, int>> CountOfLine(std::string_view line) {
  std::vector<std::string> words =
      absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
  int count = 0;
  if (words.size() < 2 || !absl::SimpleAtoi(words[1], &count)) {
    return std::nullopt;
  }
  return std::pair(words[0], count);
}

}  // namespace

FileCounts CountsOf(const std::vector<SourceFile> &files,
                    absl::FunctionRef<int(const SourceFile &)> count_in) {
  FileCounts counts;
  for (const SourceFile &file : files) {
    int count = count_in(file);
    if (count > 0) counts[file.path] = count;
  }
  return counts;
}

absl::btree_set<std::string> ListedLines(const SourceTree &tree,
                                         std::string_view path) {
  absl::btree_set<std::string> listed;
  for (std::string_view line : TextLines(tree.Text(path).value_or(""))) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && !line.starts_with('#')) listed.emplace(line);
  }
  return listed;
}

FileCounts ListedCounts(const SourceTree &tree, std::string_view path) {
  FileCounts counts;
  for (const std::string &line : ListedLines(tree, path)) {
    std::optional<std::pair<std::string, int>> row = CountOfLine(line);
    if (row.has_value()) counts[row->first] = row->second;
  }
  return counts;
}

std::vector<Refusal> CompareCounts(const SourceTree &tree,
                                   const FileCounts &actual,
                                   const CountedBreach &breach) {
  std::string_view list = breach.list.view();
  if (!tree.Text(list).has_value()) {
    return {Refusal(Phrase::About(list, "is missing, so nothing was compared"),
                    Phrase("restore it from git (the list only shrinks)"),
                    breach.rule)};
  }
  std::vector<Refusal> refusals;
  for (const std::string &line : ListedLines(tree, list)) {
    if (CountOfLine(line).has_value()) continue;
    refusals.emplace_back(
        Phrase::About(list, "has a line with no count: ", line),
        Phrase("write the line as `PATH COUNT`"), breach.rule);
  }
  FileCounts known = ListedCounts(tree, list);
  for (const auto &[path, count] : actual) {
    int allowed = CountOf(known, path);
    if (count <= allowed) continue;
    refusals.emplace_back(
        Phrase::About(path, "has ", count, " ", breach.what.view(), ", ",
                      allowed, " known (the list ", list, " does not grow)"),
        Phrase(breach.fix), breach.rule);
  }
  for (const auto &[path, count] : known) {
    int found = CountOf(actual, path);
    if (found >= count) continue;
    refusals.emplace_back(
        Phrase::About(list, "lists ", count, " for ", path, ", which has ",
                      found, " (the list only shrinks)"),
        Phrase("set the count for ", path, " to ", found,
               ", or take the entry off"),
        breach.rule);
  }
  return refusals;
}

}  // namespace dcfs
