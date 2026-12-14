// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every test that declares needs = ["smp"] (the macros tag it needs-smp)
// carries the tag no-remote-exec: race tests require KVM, and a BuildBuddy
// executor has no /dev/kvm. (A test with I/O budgets needed the tag too while
// run-qemu.sh held budgets only under KVM; since 2026-12-12 it holds them
// under emulation as well.)
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <vector>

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

TEST(NoRemoteExecBudgetsTest, EverySmpTestIsTagged) {
  std::set<std::string> tagged;
  for (const std::string &line : ReadLines("TAGGED_TESTS")) {
    tagged.insert(line);
  }
  const std::vector<std::string> smp = ReadLines("NEEDS_SMP_TESTS");
  // No test declares the need since 2026-12-13 (row F1510): the list may be
  // empty, and the check holds for the next test that does.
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
