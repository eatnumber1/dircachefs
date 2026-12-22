// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every test that declares needs = ["smp"] (the macros tag it needs-smp)
// carries the tag no-remote-exec: race tests require KVM, and a BuildBuddy
// executor has no /dev/kvm. (A test with I/O budgets needed the tag too while
// run-qemu.sh held budgets only under KVM; since 2026-12-12 it holds them
// under emulation as well.)
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

std::vector<std::string> ReadLines(std::string_view variable) {
  std::optional<std::string> path = dcfs::TestVariable(variable);
  EXPECT_TRUE(path.has_value()) << variable;
  std::ifstream in(path.value_or(""));
  EXPECT_TRUE(in.is_open()) << variable << " " << path.value_or("");
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }
  return lines;
}

TEST(NoRemoteExecBudgetsTest, EverySmpTestIsTagged) {
  absl::btree_set<std::string> tagged;
  for (const std::string &line : ReadLines("TAGGED_TESTS")) {
    tagged.insert(line);
  }
  std::vector<std::string> smp = ReadLines("NEEDS_SMP_TESTS");
  // No test declares the need since 2026-12-13 (row F1510): the list may be
  // empty, and the check holds for the next test that does.
  std::vector<std::string> untagged;
  for (const std::string &label : smp) {
    if (!tagged.contains(label)) {
      untagged.push_back(label);
    }
  }
  EXPECT_THAT(untagged, ::testing::IsEmpty())
      << "tests that declare needs = [\"smp\"] but lack no-remote-exec; fix: "
         "declare the test through qemu_test, qemu_cc_test or "
         "qemu_test_matrix, which add the tag for needs = [\"smp\"], and give "
         "it a line in tools/cache_trust_allow.txt by a `Grows:` trailer that "
         "Main judges; a test declared otherwise takes the tag itself, with a "
         "comment naming why, and the same line (test/qemu/README.md, \"Under "
         "--config=remote\")";
}

}  // namespace
