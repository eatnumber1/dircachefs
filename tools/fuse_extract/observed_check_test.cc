// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The table set against what the pinned kernels were seen to send
// (test/qemu/guest/observed_shapes.txt): an audit of one by the other that
// shares no code. For every opcode that has a fully derived row on a kernel,
// every key observed for that opcode on that kernel must be explained by one
// of the opcode's rows under the "wire:dev" mapping (wire_key.h). An observed
// key that no row explains is a shape the extractor missed.
//
// The table is at the call-site stage: the compat rewrite (dev.c's
// fuse_adjust_compat) is not applied. A row marked `compat=adjusted` is
// compared only if the protocol minor dcfs replies with
// (kFuseProtocolMinor, fuse_wire.h) is at or above every threshold the
// kernel's fuse_adjust_compat tests (the table's `compat minor < ...` row):
// below one, the kernel rewrites the request and the call-site row is not
// what goes on the wire. When the thresholds are not derived, or are above
// the minor, those rows are skipped, and the skip is printed with the
// opcodes it leaves unchecked.
#include <algorithm>
#include <cstdint>
#include <iostream>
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
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/observed.h"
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

// The opcodes (`FUSE_X` as `X`) the refusal rows name by their `op=` field.
absl::btree_set<std::string> NamedByRefusals(
    const std::vector<std::string> &refusals) {
  absl::btree_set<std::string> names;
  for (const std::string &line : refusals) {
    size_t at = line.find(" | op=");
    if (at == std::string::npos) {
      continue;
    }
    std::string_view op = std::string_view(line).substr(at + 6);
    size_t open = op.find('[');
    size_t close = op.find(']');
    if (open != std::string_view::npos && close != std::string_view::npos) {
      op = op.substr(open + 1, close - open - 1);
      absl::ConsumePrefix(&op, "FUSE_");
      names.emplace(op);
    }
  }
  return names;
}

// The largest minor the kernel's compat stage tests, from the table's
// `compat minor < 4;9;12` row; nullopt when it is not derived.
std::optional<uint32_t> LargestCompatMinor(
    const std::vector<std::string> &table) {
  for (const std::string &line : table) {
    size_t at = line.find(" compat minor < ");
    if (at == std::string::npos) {
      continue;
    }
    uint32_t largest = 0;
    for (std::string_view value : absl::StrSplit(
             std::string_view(line).substr(at + 16), ';', absl::SkipEmpty())) {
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

TEST(ObservedCheckTest, EveryObservedKeyOfADerivedOpcodeIsExplainedByARow) {
  std::string table_text = Read("TABLE");
  std::string refusals_text = Read("REFUSALS");
  absl::StatusOr<ShapeTable> observed = ParseShapeTable(Read("OBSERVED"));
  ASSERT_THAT(observed, absl_testing::IsOk());
  ASSERT_EQ(MissingReleases(*observed), "");
  for (std::string_view kernel : kPinnedReleases) {
    SCOPED_TRACE(std::string(kernel));
    std::vector<std::string> table = LinesOf(table_text, kernel);
    absl::btree_set<std::string> refused =
        NamedByRefusals(LinesOf(refusals_text, kernel));
    std::optional<uint32_t> compat = LargestCompatMinor(table);
    bool adjusted_comparable =
        compat.has_value() && *compat <= kFuseProtocolMinor;
    absl::btree_map<std::string, std::vector<DerivedRow>> rows;
    absl::btree_set<std::string> skipped;
    for (const std::string &line : table) {
      if (!absl::StrContains(line, " derived | ")) {
        continue;
      }
      absl::StatusOr<DerivedRow> row = ParseDerivedRow(line);
      ASSERT_THAT(row, absl_testing::IsOk());
      if (row->compat == "adjusted" && !adjusted_comparable) {
        skipped.insert(absl::StrCat(row->opcode, " (compat)"));
      } else if (refused.contains(row->opcode)) {
        skipped.insert(absl::StrCat(row->opcode, " (a refusal names it)"));
      } else {
        rows[row->opcode].push_back(*std::move(row));
      }
    }
    int keys_checked = 0;
    for (const auto &[opcode, opcode_rows] : rows) {
      absl::btree_set<std::string> wire;
      for (const DerivedRow &row : opcode_rows) {
        wire.insert(WireDevKey(row));
      }
      for (const std::string &key : observed->at(std::string(kernel))) {
        if (!absl::StartsWith(key, absl::StrCat(opcode, " "))) {
          continue;
        }
        ++keys_checked;
        bool explained = std::ranges::any_of(wire, [&](const std::string &w) {
          return Explains(w, key);
        });
        EXPECT_TRUE(explained)
            << "a shape the extractor missed: the kernel sent `" << key
            << "`, and the rows of " << opcode << " say only: "
            << absl::StrJoin(wire, " or ", [](std::string *out, auto &w) {
                 absl::StrAppend(out, "`", w, "`");
               });
      }
    }
    std::cout << kernel << ": " << rows.size() << " opcodes checked ("
              << keys_checked << " observed keys); skipped: "
              << absl::StrJoin(skipped, ", ") << "\n";
    EXPECT_GT(keys_checked, 0) << "a cross-check that compared nothing";
  }
}

}  // namespace
}  // namespace dcfs
