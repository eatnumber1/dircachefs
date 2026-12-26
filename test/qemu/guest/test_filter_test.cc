// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel facts `bazel test --test_filter` (F1560) rests on: a
// GTEST_FILTER=<filter> word of the kernel command line is in the environment
// of the test binary, whole, and gtest runs the cases it names. The target
// sets TESTBRIDGE_TEST_ONLY, as --test_filter does, so that run-qemu.sh and
// uml_runner pass the word; the Dropped cases fail if they run.
#include <string>

#include "absl/status/statusor.h"
#include "bedrock/proc_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(FilterTest, Kept) {
  absl::StatusOr<std::string> environment = ReadProcFile("/proc/self/environ");
  ASSERT_TRUE(environment.ok()) << environment.status();
  // NUL-separated: the word is a whole variable, the pattern's ":" and "-"
  // and "*" as given.
  std::string word = "GTEST_FILTER=FilterTest.Kept:Other.*-Other.Dropped";
  word += '\0';
  EXPECT_THAT(*environment, testing::HasSubstr(word));
}

TEST(FilterTest, Dropped) { FAIL() << "the filter should have dropped this"; }

TEST(Other, Ran) {}

TEST(Other, Dropped) { FAIL() << "the filter should have dropped this"; }

}  // namespace
}  // namespace dcfs
