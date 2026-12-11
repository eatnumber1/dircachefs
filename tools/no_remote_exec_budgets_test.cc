// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every test with a line in test/qemu/guest/io_budgets.txt carries the tag
// no-remote-exec. run-qemu.sh holds a run to its I/O budgets only under KVM
// (guest/strace_lib.sh's budget_unheld_reason returns "TCG" otherwise), and
// a BuildBuddy executor has no /dev/kvm: such a test run there would pass
// with an I/O-count regression unchecked. So does every test that declares
// needs = ["smp"] (the macros tag it needs-smp): race tests require KVM.
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

std::vector<std::string> ReadLines(const char *variable) {
  const char *path = std::getenv(variable);
  EXPECT_NE(path, nullptr) << variable;
  std::ifstream in(path == nullptr ? "" : path);
  EXPECT_TRUE(in.is_open()) << variable << " " << (path == nullptr ? "" : path);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }
  return lines;
}

TEST(NoRemoteExecBudgetsTest, EveryBudgetedTestIsTagged) {
  std::set<std::string> tagged;
  for (const std::string &line : ReadLines("TAGGED_TESTS")) {
    tagged.insert(line);
  }
  std::set<std::string> budgeted;
  for (const std::string &line : ReadLines("IO_BUDGETS")) {
    if (absl::StartsWith(line, "//")) {
      budgeted.insert(std::string(*absl::StrSplit(line, ' ').begin()));
    }
  }
  ASSERT_FALSE(budgeted.empty());
  std::vector<std::string> untagged;
  for (const std::string &label : budgeted) {
    if (!tagged.contains(label)) {
      untagged.push_back(label);
    }
  }
  EXPECT_THAT(untagged, ::testing::IsEmpty())
      << "tests with I/O budgets that lack the tag no-remote-exec";
}

TEST(NoRemoteExecBudgetsTest, EverySmpTestIsTagged) {
  std::set<std::string> tagged;
  for (const std::string &line : ReadLines("TAGGED_TESTS")) {
    tagged.insert(line);
  }
  const std::vector<std::string> smp = ReadLines("NEEDS_SMP_TESTS");
  ASSERT_FALSE(smp.empty()) << "no test is tagged needs-smp";
  std::vector<std::string> untagged;
  for (const std::string &label : smp) {
    if (!tagged.contains(label)) {
      untagged.push_back(label);
    }
  }
  EXPECT_THAT(untagged, ::testing::IsEmpty())
      << "tests that declare needs = [\"smp\"] but lack no-remote-exec";
}

}  // namespace
