// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The table set against what the pinned kernels were seen to send
// (fusewire/testonly/observed_shapes.txt). For every opcode with a fully
// derived row on a kernel, each key observed for it must be explained by one
// of its rows under "wire:dev" (wire_key.h); one that is not is a shape the
// extractor missed. A `compat=adjusted` row is compared only when dcfs's
// protocol minor (kFuseProtocolMinor) is at or above every minor the kernel's
// fuse_adjust_compat tests (the table's `compat minor < ...` row, absent
// when the stage is unconditional). The rest are listed.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/observed.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/table.h"
#include "tools/fuse_extract/wire_key.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

std::string Read(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  EXPECT_THAT(text, absl_testing::IsOk());
  return text.ok() ? *std::move(text) : "";
}

std::vector<std::string> LinesOf(std::string_view text,
                                 std::string_view kernel) {
  std::vector<std::string> lines;
  std::string prefix = absl::StrCat(kernel, " ");
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (absl::StartsWith(line, prefix)) {
      lines.emplace_back(line);
    }
  }
  return lines;
}

// The opcode (`FUSE_X` as `X`) a refusal row names by its `op=` field, or "".
std::string OpcodeNamedBy(std::string_view line) {
  absl::StatusOr<std::optional<OpField>> field = OpFieldOf(line);
  if (!field.ok()) {
    ADD_FAILURE() << field.status();
    return "";
  }
  if (!field->has_value()) {
    return "";
  }
  std::string_view op = (*field)->text;
  size_t open = op.find('[');
  size_t close = op.find(']');
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return "";
  }
  op = op.substr(open + 1, close - open - 1);
  absl::ConsumePrefix(&op, "FUSE_");
  return std::string(op);
}

// The largest minor the kernel's compat stage tests, from the table's
// `compat minor < 4;9;12` row; nullopt when it is not derived.
std::optional<uint32_t> LargestCompatMinor(
    const std::vector<std::string> &table) {
  constexpr std::string_view kRow = " compat minor < ";
  for (const std::string &line : table) {
    size_t at = line.find(kRow);
    if (at == std::string::npos) {
      continue;
    }
    uint32_t largest = 0;
    for (std::string_view value :
         absl::StrSplit(std::string_view(line).substr(at + kRow.size()), ';')) {
      uint32_t minor = 0;
      if (!absl::SimpleAtoi(value, &minor)) {
        return std::nullopt;
      }
      largest = std::max(largest, minor);
    }
    return largest;
  }
  return std::nullopt;
}

// The rows of one kernel that are compared, by opcode, and what is not.
struct Comparable {
  absl::btree_map<std::string, std::vector<DerivedRow>> rows;
  absl::btree_set<std::string> skipped;
};

Comparable ComparableRows(const std::vector<std::string> &table,
                          const std::vector<std::string> &refusals) {
  // A refusal that names no opcode (the C of the table's `incomplete
  // opcodes` row) skips nothing, though it may be a send of an opcode with
  // derived rows, whose keys are then compared against those rows alone: a
  // false red at worst, never a false green (leaving it out only compares
  // more keys).
  absl::btree_set<std::string> refused;
  for (const std::string &line : refusals) {
    refused.insert(OpcodeNamedBy(line));
  }
  // No `compat minor < N` row (`compat unconditional` or `not derived`):
  // the stage may rewrite a request at any minor, so no adjusted row is
  // what goes on the wire.
  std::optional<uint32_t> compat = LargestCompatMinor(table);
  bool adjusted_comparable =
      compat.has_value() && *compat <= kFuseProtocolMinor;
  std::string compat_skip =
      compat.has_value() ? " (compat: a minor above dcfs's)"
                         : " (compat: the stage is not `minor < N` alone)";
  Comparable comparable;
  for (const std::string &line : table) {
    if (!absl::StrContains(line, " derived | ") ||
        absl::StrContains(line, kUnfilledRow)) {
      continue;
    }
    absl::StatusOr<DerivedRow> row = ParseDerivedRow(line);
    if (!row.ok()) {
      ADD_FAILURE() << row.status();
      continue;
    }
    if (row->compat == "adjusted" && !adjusted_comparable) {
      comparable.skipped.insert(absl::StrCat(row->opcode, compat_skip));
    } else if (refused.contains(row->opcode)) {
      comparable.skipped.insert(
          absl::StrCat(row->opcode, " (a refusal names it)"));
    } else {
      comparable.rows[row->opcode].push_back(*std::move(row));
    }
  }
  return comparable;
}

// The number of observed keys of `opcode` compared; each one that no row
// explains is a failure.
int CompareOpcode(const std::string &opcode,
                  const std::vector<DerivedRow> &rows, const ShapeSet &seen) {
  absl::btree_set<std::string> wire;
  for (const DerivedRow &row : rows) {
    wire.insert(WireDevKey(row));
  }
  int compared = 0;
  for (const std::string &key : seen) {
    if (!absl::StartsWith(key, absl::StrCat(opcode, " "))) {
      continue;
    }
    ++compared;
    EXPECT_TRUE(std::ranges::any_of(
        wire, [&](const std::string &w) { return Explains(w, key); }))
        << "a shape the extractor missed: the kernel sent `" << key
        << "`, and the rows of " << opcode
        << " say only: " << absl::StrJoin(wire, " or ");
  }
  return compared;
}

// A refusal quotes C source before its real `op=` field.
TEST(ObservedCheckTest, TheOpcodeANamedRowNamesIsFromItsRealField) {
  EXPECT_EQ(OpcodeNamedBy("7.3.9 a.c:f#1 not derived: `a | op=3[FUSE_X]` x | "
                          "op=22[FUSE_GETXATTR]"),
            "GETXATTR");
}

TEST(ObservedCheckTest, EveryObservedKeyOfADerivedOpcodeIsExplainedByARow) {
  std::string table_text = Read("TABLE");
  std::string refusals_text = Read("REFUSALS");
  absl::StatusOr<ShapeTable> observed = ParseShapeTable(Read("OBSERVED"));
  ASSERT_THAT(observed, absl_testing::IsOk());
  ASSERT_EQ(MissingReleases(*observed), "");
  for (std::string_view kernel : kPinnedReleases) {
    SCOPED_TRACE(std::string(kernel));
    Comparable comparable = ComparableRows(LinesOf(table_text, kernel),
                                           LinesOf(refusals_text, kernel));
    int compared = 0;
    for (const auto &[opcode, rows] : comparable.rows) {
      compared +=
          CompareOpcode(opcode, rows, observed->at(std::string(kernel)));
    }
    absl::PrintF("%s: %d opcodes checked (%d observed keys); skipped: %s\n",
                 kernel, comparable.rows.size(), compared,
                 absl::StrJoin(comparable.skipped, ", "));
    EXPECT_GT(compared, 0) << "a cross-check that compared nothing";
  }
}

}  // namespace
}  // namespace dcfs
