// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exit contract (tools/rule_check_main.cc), run in a guest with
// files of its own.
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kTool[] = "/test/data/rule_check_static";
constexpr char kWords[] = "/tmp/words.txt";
constexpr char kRule[] = "/tmp/rule.md";
constexpr char kMissing[] = "/tmp/no-such-file";

// The tool's exit status and what it printed.
struct Result {
  int exit_code;
  std::string output;
};

Result RunTool(const std::vector<std::string> &arguments) {
  std::vector<std::string> argv = {kTool};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  absl::StatusOr<ProgramRun> run = RunProgram(kTool, argv, Capture::kOutput);
  if (!run.ok()) return {.exit_code = -1, .output = run.status().ToString()};
  return {.exit_code = WEXITSTATUS(run->wait_status), .output = run->output};
}

class RuleCheckMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(WriteStringToFile(kWords, "term code\nverb run runs\n"),
                IsOk());
    ASSERT_THAT(WriteRule("Code must run."), IsOk());
  }

  static absl::Status WriteRule(std::string_view text) {
    return WriteStringToFile(kRule,
                             absl::StrCat("---\nid: rule-a\n---\n\n", text));
  }
};

TEST_F(RuleCheckMainTest, AcceptedRulesExitZeroAndPrintNothing) {
  Result result = RunTool({kWords, kRule});
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.output, IsEmpty());
}

TEST_F(RuleCheckMainTest, ARefusedRuleExitsThreeWithItsRefusal) {
  ASSERT_THAT(WriteRule("Code must nuke."), IsOk());
  Result result = RunTool({kWords, kRule});
  EXPECT_EQ(result.exit_code, 3);
  EXPECT_THAT(result.output, HasSubstr("has 'nuke' where"));
}

TEST_F(RuleCheckMainTest, AFileThatCannotBeReadExitsTwo) {
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{kMissing, kRule}, {kWords, kMissing}}) {
    Result result = RunTool(arguments);
    EXPECT_EQ(result.exit_code, 2);
    EXPECT_THAT(result.output, HasSubstr(kMissing));
  }
}

TEST_F(RuleCheckMainTest, AWordListThatIsRefusedExitsTwo) {
  ASSERT_THAT(WriteStringToFile(kWords, "noun code\n"), IsOk());
  Result result = RunTool({kWords, kRule});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.output, HasSubstr("line 1: is none of"));
}

TEST_F(RuleCheckMainTest, NoArgumentsExitTwoWithTheUsage) {
  Result result = RunTool({});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.output, HasSubstr("usage: rule_check WORDS FILE..."));
}

}  // namespace
}  // namespace dcfs
