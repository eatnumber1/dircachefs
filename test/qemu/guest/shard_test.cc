// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// qemu_cc_test's shard_count, through a real guest: the target runs as two
// Bazel shards, run-qemu.sh gives the guest's gtest GTEST_TOTAL_SHARDS and
// GTEST_SHARD_INDEX, and the three cases are shared between them (gtest deals
// them out in turn). A shard that was not given its variables would run every
// case without them and fail here.
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// getenv is a banned mt-unsafe call: the variables are the process's own
// environment block, NUL-separated.
void ExpectGivenAShard() {
  absl::StatusOr<std::string> environment =
      testonly::ReadFileToString("/proc/self/environ");
  ASSERT_TRUE(environment.ok()) << environment.status();
  std::vector<std::string_view> words =
      absl::StrSplit(*environment, '\0', absl::SkipEmpty());
  EXPECT_TRUE(absl::c_linear_search(words, "GTEST_TOTAL_SHARDS=2"))
      << "the guest was not given its shard";
  EXPECT_TRUE(absl::c_linear_search(words, "GTEST_SHARD_INDEX=0") ||
              absl::c_linear_search(words, "GTEST_SHARD_INDEX=1"));
}

TEST(ShardTest, First) { ExpectGivenAShard(); }
TEST(ShardTest, Second) { ExpectGivenAShard(); }
TEST(ShardTest, Third) { ExpectGivenAShard(); }

}  // namespace
}  // namespace dcfs
