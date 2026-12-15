// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a process reads of its own environment (/proc/self/environ, as it
// started): run test/qemu/environment_probe under environments chosen here.
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOk;

// What the probe in `mode` prints, started with exactly `variables` as its
// environment.
std::string Probe(const std::string &mode,
                  std::vector<std::pair<std::string, std::string>> variables) {
  absl::StatusOr<Environment> own = EnvironmentOfThisProcess();
  EXPECT_THAT(own, IsOk());
  if (!own.ok()) return "";
  std::string path =
      absl::StrCat(own->Get("TEST_SRCDIR").value_or(""), "/environment_probe");
  std::vector<std::string> argv = {"environment_probe", mode};
  SpawnOptions options;
  options.capture = SpawnCapture::kStdout;
  options.environment = variables;
  options.replace_environment = true;
  absl::StatusOr<SpawnResult> result = Spawn(path, argv, options);
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return "";
  EXPECT_TRUE(WIFEXITED(result->wait_status));
  EXPECT_EQ(WEXITSTATUS(result->wait_status), 0);
  return result->output;
}

TEST(EnvironmentProbeTest,
     TheShardWordIsThatOfTheEnvironmentTheProcessStartedIn) {
  // Chosen: the shard count and the zero-based index the environment names.
  EXPECT_EQ(Probe("shard-word",
                  {{"GTEST_TOTAL_SHARDS", "5"}, {"GTEST_SHARD_INDEX", "2"}}),
            "[ shard=3/5]\n");
  EXPECT_EQ(Probe("shard-word", {{"OTHER", "5"}}), "[]\n");
}

TEST(EnvironmentProbeTest, AnEmptyEnvironmentIsEmptyNotAnError) {
  EXPECT_EQ(Probe("entries", {}), "entries: 0\n");
  EXPECT_EQ(Probe("entries", {{"A", "1"}, {"B", "2"}}), "entries: 2\n");
}

}  // namespace
}  // namespace dcfs::testonly
