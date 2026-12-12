// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_needs_rows.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace test_needs {

std::vector<Row> ParseRows(const std::string &text,
                           std::vector<std::string> *problems) {
  std::vector<Row> rows;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields = absl::StrSplit(line, " | ");
    if (fields.size() != 3 || !absl::StartsWith(fields[0], "//") ||
        fields[1].empty() || fields[2].empty()) {
      problems->push_back(absl::StrCat(
          "line ", number, ": not `//label | need | evidence`: ", line));
      continue;
    }
    rows.push_back({number, fields[0], fields[1], fields[2]});
  }
  return rows;
}

namespace {

// The guest tests of the graph with a row of a need other than cpus_faster.
std::set<std::string> Needy(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  std::set<std::string> labels;
  for (const Row &row : rows) {
    const auto rule = rules.find(row.label);
    if (rule != rules.end() && guest_graph::IsGuestTest(rule->second) &&
        row.need != "cpus_faster") {
      labels.insert(row.label);
    }
  }
  return labels;
}

}  // namespace

uint32_t NameHash(std::string_view name) {
  uint32_t h = 0;
  for (unsigned char byte : name) h = h * 31 + byte;
  return h;
}

int ShardOf(std::string_view name, int k) {
  return static_cast<int>(NameHash(name) % static_cast<uint32_t>(k)) + 1;
}

std::set<std::string> FitsAsItIs(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  const std::set<std::string> needy = Needy(rules, rows);
  std::set<std::string> fit;
  for (const auto &[label, rule] : rules) {
    if (guest_graph::IsGuestTest(rule) && !needy.contains(label)) {
      fit.insert(label);
    }
  }
  return fit;
}

std::set<std::string> WithNeeds(
    const std::map<std::string, guest_graph::Rule> &rules,
    const std::vector<Row> &rows) {
  return Needy(rules, rows);
}

}  // namespace test_needs
