// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/table.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

std::vector<std::string> SortedLines(std::string_view text) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    lines.emplace_back(line);
  }
  std::ranges::sort(lines);
  return lines;
}

}  // namespace

std::string MergeTable(const std::vector<std::string> &texts) {
  std::vector<std::string> comments;
  std::vector<std::string> rows;
  for (const std::string &text : texts) {
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      (line.front() == '#' ? comments : rows).emplace_back(line);
    }
  }
  std::ranges::sort(rows);
  std::string table;
  for (const std::string &line : comments) {
    absl::StrAppend(&table, line, "\n");
  }
  for (const std::string &line : rows) {
    absl::StrAppend(&table, line, "\n");
  }
  return table;
}

RowKind KindOf(std::string_view line) {
  return absl::StrContains(line, " not derived") &&
                 !absl::StrContains(line, " compat not derived")
             ? RowKind::kRefusal
             : RowKind::kTable;
}

std::string BuildFile(std::string_view old_file,
                      const std::vector<std::string> &row_texts,
                      RowKind kind) {
  std::string header;
  for (std::string_view line :
       absl::StrSplit(old_file, '\n', absl::SkipEmpty())) {
    if (line.front() == '#') {
      absl::StrAppend(&header, line, "\n");
    }
  }
  std::vector<std::string> rows;
  for (const std::string &text : row_texts) {
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      if (line.front() != '#' && KindOf(line) == kind) {
        rows.emplace_back(line);
      }
    }
  }
  std::ranges::sort(rows);
  std::string file = header;
  for (const std::string &row : rows) {
    absl::StrAppend(&file, row, "\n");
  }
  return file;
}

std::string DiffTable(std::string_view expected, std::string_view actual) {
  std::vector<std::string> want = SortedLines(expected);
  std::vector<std::string> got = SortedLines(actual);
  std::string diff;
  size_t w = 0;
  size_t g = 0;
  while (w < want.size() || g < got.size()) {
    if (g == got.size() || (w < want.size() && want[w] < got[g])) {
      absl::StrAppend(&diff, "- ", want[w++], "\n");
    } else if (w == want.size() || got[g] < want[w]) {
      absl::StrAppend(&diff, "+ ", got[g++], "\n");
    } else {
      ++w;
      ++g;
    }
  }
  return diff;
}

std::string TableMismatch(std::string_view expected, std::string_view actual,
                          std::string_view regenerate) {
  return absl::StrCat(
      "the kernels' own fs/fuse source gives a table that differs from the "
      "checked-in one (- checked in, + from the kernels):\n",
      DiffTable(expected, actual), "fix: regenerate with ", regenerate, "\n");
}

}  // namespace dcfs
