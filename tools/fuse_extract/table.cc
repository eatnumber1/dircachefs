// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/table.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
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

// The text of a hand-built request's row (survey.h, HandBuiltRows).
constexpr std::string_view kHandBuilt = " not modelled: hand-built request";

}  // namespace

absl::StatusOr<std::optional<OpField>> OpFieldOf(std::string_view) {
  return std::nullopt;
}

absl::StatusOr<std::string> IncompleteRow(std::string_view kernel,
                                          std::span<const std::string> rows) {
  constexpr std::string_view kOp = " | op=";
  absl::btree_map<int64_t, std::string> opcodes;
  int unnamed = 0;
  for (std::string_view row : rows) {
    if (KindOf(row) != RowKind::kRefusal &&
        !absl::StrContains(row, kHandBuilt)) {
      continue;
    }
    size_t at = row.find(kOp);
    std::string_view op =
        at == std::string_view::npos ? "" : row.substr(at + kOp.size());
    op = op.substr(0, op.find(" | "));
    int64_t number = 0;
    if (!absl::SimpleAtoi(op.substr(0, op.find('[')), &number)) {
      ++unnamed;
      continue;
    }
    opcodes.try_emplace(number, op);
  }
  std::vector<std::string_view> names;
  names.reserve(opcodes.size());
  for (const auto &[number, name] : opcodes) {
    names.push_back(name);
  }
  return absl::StrCat(kernel, " incomplete opcodes: ",
                      names.empty() ? "-" : absl::StrJoin(names, " "),
                      " | rows naming no opcode: ", unnamed);
}

RowKind KindOf(std::string_view line) {
  return absl::StrContains(line, " not derived") &&
                 !absl::StrContains(line, " compat not derived") &&
                 !absl::StrContains(line, kHandBuilt)
             ? RowKind::kRefusal
             : RowKind::kTable;
}

std::string BuildFile(std::string_view old_file,
                      const std::vector<std::string> &row_texts, RowKind kind) {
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
      if (KindOf(line) == kind) {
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
