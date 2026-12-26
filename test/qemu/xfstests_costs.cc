// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/xfstests_costs.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr size_t kColumns = 10;
using Line = std::array<std::string, kColumns>;

Line CellsOf(const XfstestComparison &row) {
  std::string wall = absl::StrCat(row.dcfs.wall);
  std::string cpu = absl::StrFormat("%.1f", row.dcfs.cpu);
  if (!row.extra.has_value()) {
    return {row.test, row.dcfs.status, wall, "-", "-", cpu, "-", "-", "-", "-"};
  }
  return {row.test,
          row.dcfs.status,
          wall,
          absl::StrCat(row.extra->native_wall),
          absl::StrCat(row.extra->wall),
          cpu,
          absl::StrFormat("%.1f", row.extra->waiting),
          absl::StrCat(row.extra->writes),
          absl::StrCat(row.extra->flushes),
          absl::StrCat(row.extra->sectors_written)};
}

}  // namespace

absl::btree_map<std::string, XfstestCost> ParseXfstestsCosts(
    std::string_view log) {
  static const absl::NoDestructor<RE2> kLine(
      R"(xfstests: (generic/\d+) (\w+) (\d+)s dcfs-cpu=([0-9.]+)s )"
      R"(reads=\d+ writes=(\d+) sectors_read=\d+ sectors_written=(\d+) )"
      R"(flushes=(\d+)(?:: .*)?\r*)");
  absl::btree_map<std::string, XfstestCost> tests;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    std::string test;
    XfstestCost cost;
    if (RE2::FullMatch(line, *kLine, &test, &cost.status, &cost.wall, &cost.cpu,
                       &cost.writes, &cost.sectors_written, &cost.flushes)) {
      tests.insert_or_assign(test, cost);
    }
  }
  return tests;
}

absl::StatusOr<std::vector<XfstestComparison>> CompareXfstestsCosts(
    std::string_view dcfs_log, std::string_view native_log) {
  absl::btree_map<std::string, XfstestCost> dcfs = ParseXfstestsCosts(dcfs_log);
  absl::btree_map<std::string, XfstestCost> native =
      ParseXfstestsCosts(native_log);
  if (dcfs.empty() || native.empty()) {
    return InvalidArgumentErrorBuilder()
           << "no cost lines in the " << (dcfs.empty() ? "dcfs" : "native")
           << " log (lines like \"xfstests: generic/001 pass 12s "
              "dcfs-cpu=2.500s reads=10 writes=40 ...\")";
  }
  std::vector<XfstestComparison> rows;
  for (const auto &[test, cost] : dcfs) {
    XfstestComparison row = {.test = test, .dcfs = cost, .extra = std::nullopt};
    if (auto found = native.find(test); found != native.end()) {
      const XfstestCost &base = found->second;
      int64_t wall = cost.wall - base.wall;
      row.extra = {
          .native_wall = base.wall,
          .wall = wall,
          .waiting = static_cast<double>(wall) - cost.cpu,
          .writes = cost.writes - base.writes,
          .sectors_written = cost.sectors_written - base.sectors_written,
          .flushes = cost.flushes - base.flushes};
    }
    rows.push_back(std::move(row));
  }
  // Tests with the same extra time stay in the order of their names.
  absl::c_stable_sort(
      rows, [](const XfstestComparison &a, const XfstestComparison &b) {
        if (!a.extra.has_value() || !b.extra.has_value()) {
          return a.extra.has_value() && !b.extra.has_value();
        }
        return a.extra->wall > b.extra->wall;
      });
  return rows;
}

std::string XfstestsCostsTable(const std::vector<XfstestComparison> &rows) {
  std::vector<Line> lines = {{"test", "status", "dcfs_s", "native_s", "extra_s",
                              "cpu_s", "waiting_s", "extra_writes",
                              "extra_flushes", "extra_sectors_written"}};
  absl::c_transform(rows, std::back_inserter(lines), CellsOf);
  std::array<size_t, kColumns> widths = {};
  for (const Line &line : lines) {
    for (size_t i = 0; i < line.size(); ++i) {
      widths.at(i) = std::max(widths.at(i), line.at(i).size());
    }
  }
  std::string table;
  for (const Line &line : lines) {
    std::string text;
    for (size_t i = 0; i < line.size(); ++i) {
      absl::StrAppendFormat(&text, "%-*s  ", static_cast<int>(widths.at(i)),
                            line.at(i));
    }
    absl::StrAppend(&table, absl::StripTrailingAsciiWhitespace(text), "\n");
  }
  return table;
}

}  // namespace dcfs
