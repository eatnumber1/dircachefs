// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints the guest tests that fit as they are: those with no row, or only
// cpus_faster rows, in test/qemu/test_needs.txt. Such a test needs nothing
// of its environment, so it can move to another one with no further work.
//
// Usage: test_needs_fit TEST_GRAPH MANUAL_TEST_GRAPH TEST_NEEDS OUTPUT
// (the XML of //tools:test_graph and //tools:manual_test_graph, the needs
// file, and the file to write, one label on a line, sorted).
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "tools/guest_test_graph.h"
#include "tools/test_needs_rows.h"

namespace {

// The command line of the usage above: the program and four arguments.
constexpr int kArgumentCount = 5;
constexpr int kNeedsArgument = 3;
constexpr int kOutputArgument = 4;

// The file's text, or nothing when it cannot be read or is empty: an empty
// input would give an empty list that looks like a result.
std::optional<std::string> Slurp(const std::string &path) {
  std::ifstream in(path);
  if (!in) {
    std::cerr << "test_needs_fit: cannot read " << path << "\n";
    return std::nullopt;
  }
  std::string text((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  if (text.empty()) {
    std::cerr << "test_needs_fit: " << path << " is empty\n";
    return std::nullopt;
  }
  return text;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != kArgumentCount) {
    std::cerr << "usage: test_needs_fit TEST_GRAPH MANUAL_TEST_GRAPH "
                 "TEST_NEEDS OUTPUT\n";
    return 2;
  }
  auto graph = Slurp(argv[1]);
  auto manual_graph = Slurp(argv[2]);
  auto needs = Slurp(argv[kNeedsArgument]);
  if (!graph || !manual_graph || !needs) return 1;
  auto rules = guest_graph::ReadGraph(absl::StrCat(*graph, *manual_graph));
  std::vector<std::string> problems;
  auto rows = test_needs::ParseRows(*needs, &problems);
  for (const std::string &problem : problems) std::cerr << problem << "\n";
  if (!problems.empty()) return 1;
  std::ofstream out(argv[kOutputArgument]);
  for (const std::string &label : test_needs::FitsAsItIs(rules, rows)) {
    out << label << "\n";
  }
  return out ? 0 : 1;
}
