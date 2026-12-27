// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's flags and exit codes (tools/graph_diff_main.cc), over two
// graphs written in the guest.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

constexpr char kTool[] = "/test/data/graph_diff_tool_static";
constexpr char kBase[] = "/tmp/graph-diff-base";
constexpr char kTip[] = "/tmp/graph-diff-tip";
// chosen: the usual file mode, rw-r--r--.
constexpr mode_t kFileMode = 0644;
constexpr std::string_view kTestT =
    R"({"type":"RULE","rule":{"name":"//a:t","ruleClass":"cc_test"}})"
    "\n";
constexpr std::string_view kTestU =
    R"({"type":"RULE","rule":{"name":"//a:u","ruleClass":"cc_test"}})"
    "\n";

absl::Status Write(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path,
                                 O_CREAT | O_TRUNC | O_WRONLY, kFileMode));
  return BackingWrite(fd, text.data(), text.size()).status();
}

absl::StatusOr<CommandResult> Tool(const std::vector<std::string> &flags) {
  std::vector<std::string> argv = {kTool};
  argv.insert(argv.end(), flags.begin(), flags.end());
  ProcessRunner runner("/bin");
  return runner.Run(argv);
}

TEST(GraphDiffMain, UnchangedGraphsExitZeroAndPrintTheReport) {
  ASSERT_THAT(Write(kBase, kTestT), IsOk());
  ASSERT_THAT(Write(kTip, kTestT), IsOk());
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({absl::StrCat("--base=", kBase), absl::StrCat("--tip=", kTip)}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("graph_diff: ACCEPTED"));
}

TEST(GraphDiffMain, ATestGoneExitsThree) {
  ASSERT_THAT(Write(kBase, kTestT), IsOk());
  ASSERT_THAT(Write(kTip, kTestU), IsOk());
  ASSERT_OK_AND_ASSIGN(
      CommandResult result,
      Tool({absl::StrCat("--base=", kBase), absl::StrCat("--tip=", kTip)}));
  EXPECT_EQ(result.exit_code, 3) << result.output;
  EXPECT_THAT(result.output, HasSubstr("//a:t: it is gone"));
}

TEST(GraphDiffMain, ANeededFlagMissingIsUsageExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({absl::StrCat("--base=", kBase)}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("usage: graph_diff_tool"));
}

TEST(GraphDiffMain, APositionalArgumentIsAUsageErrorExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result,
                       Tool({absl::StrCat("--base=", kBase),
                             absl::StrCat("--tip=", kTip), "stray"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("usage: graph_diff_tool"));
}

TEST(GraphDiffMain, AnUnknownFlagIsAbseilsExitOne) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"--bogus"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
}

}  // namespace
}  // namespace dcfs
