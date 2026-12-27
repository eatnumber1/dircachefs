// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints the guest tests that fit as they are: those with no row, or only
// cpus_faster rows, in test/qemu/test_needs.txt. Such a test needs nothing
// of its environment, so it can move to another one with no further work.
//
// Usage: test_needs_fit TEST_GRAPH TEST_NEEDS OUTPUT
// (the XML of //tools:test_graph, which holds the manual tests too, the needs
// file, and the file to write, one label on a line, sorted).
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "groundrules/refusal.h"
#include "tools/guest_test_graph.h"
#include "tools/test_needs_rows.h"

namespace {

// The command line of the usage above: the program and three arguments.
constexpr int kArgumentCount = 4;
constexpr int kNeedsArgument = 2;
constexpr int kOutputArgument = 3;

// The file's text, or nothing when it cannot be read or is empty: an empty
// input would give an empty list that looks like a result.
std::optional<std::string> Slurp(const std::string &path) {
  std::ifstream in(path);
  if (!in) {
    absl::FPrintF(stderr, "test_needs_fit: cannot read %s\n", path);
    return std::nullopt;
  }
  std::string text((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  if (text.empty()) {
    absl::FPrintF(stderr, "test_needs_fit: %s is empty\n", path);
    return std::nullopt;
  }
  return text;
}

}  // namespace

int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  if (argc != kArgumentCount) {
    absl::FPrintF(stderr,
                  "usage: test_needs_fit TEST_GRAPH TEST_NEEDS OUTPUT\n");
    return 2;
  }
  auto graph = Slurp(std::string(args[1]));
  auto needs = Slurp(std::string(args[kNeedsArgument]));
  if (!graph || !needs) return 1;
  auto rules = dcfs::ReadGuestGraph(*graph);
  std::vector<dcfs::Refusal> problems;
  auto rows =
      dcfs::WithVariantRows(rules, dcfs::ParseNeedRows(*needs, &problems));
  absl::FPrintF(stderr, "%s", dcfs::Report(problems));
  if (!problems.empty()) return 1;
  std::ofstream out{std::string(args[kOutputArgument])};
  for (const std::string &label : dcfs::FitsAsItIs(rules, rows)) {
    out << label << "\n";
  }
  return out ? 0 : 1;
}
