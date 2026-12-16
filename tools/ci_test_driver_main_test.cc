// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exits over the real host (tools/ci_test_driver_main.cc): what
// it writes goes to the process's own standard output and error, and a
// workspace it cannot enter ends it before the driver runs. Output and error
// come back together (CommandResult::output).
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/process_runner.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kTool[] = "/test/data/ci_test_driver_static";

// The tool with the test's own environment (it holds LLVM_PROFILE_FILE, which
// the coverage run reads the tool's profile from) less the workspace, and
// `env` added.
absl::StatusOr<CommandResult> Tool(const std::vector<std::string> &env,
                                   const std::vector<std::string> &flags) {
  std::vector<std::string> argv = {"env", "-u", "BUILD_WORKSPACE_DIRECTORY"};
  argv.insert(argv.end(), env.begin(), env.end());
  argv.emplace_back(kTool);
  argv.insert(argv.end(), flags.begin(), flags.end());
  ProcessRunner runner("/bin");
  return runner.Run(argv);
}

TEST(CiTestDriverMain, PrintedQueriesGoToStandardOutputWithExitZero) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/bin"}, {"--print-queries", "--sizes=small"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("attr(size, '^small$'"));
  EXPECT_THAT(result.output, Not(HasSubstr("test.sh:")));
}

TEST(CiTestDriverMain, AListingThatCannotRunBazelSaysSoOnStandardErrorExitOne) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/nonexistent-ci-path"}, {"--shard=0/1", "--sizes=small"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
  EXPECT_THAT(result.output,
              HasSubstr("test.sh: the listing of the tests failed (sizes "
                        "small)"));
}

TEST(CiTestDriverMain, AWorkspaceThatCannotBeEnteredExitsOneNamingIt) {
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({"PATH=/bin", "BUILD_WORKSPACE_DIRECTORY=/nonexistent-ci-workspace"},
           {"--print-queries"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
  EXPECT_THAT(result.output, HasSubstr("test.sh:"));
  EXPECT_THAT(result.output, HasSubstr("/nonexistent-ci-workspace"));
  EXPECT_THAT(result.output, Not(HasSubstr("usage:")));
}

}  // namespace
}  // namespace dcfs
