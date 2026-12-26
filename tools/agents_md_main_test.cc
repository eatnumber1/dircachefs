// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exit contract (tools/agents_md_main.cc), run in a guest with
// files of its own.
#include <sys/wait.h>

#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kTool[] = "/test/data/agents_md_static";
constexpr char kTemplate[] = "/tmp/_agents.md";
constexpr char kPage[] = "/tmp/AGENTS.md";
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

class AgentsMdMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(WriteStringToFile(kTemplate, "# Rules\n"), IsOk());
    ASSERT_THAT(WriteStringToFile(kPage, "# Rules\n"), IsOk());
  }
};

TEST_F(AgentsMdMainTest, PrintsThePage) {
  Result result = RunTool({kTemplate, kPage});
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_EQ(result.output, "# Rules\n");
}

TEST_F(AgentsMdMainTest, CheckAcceptsThePageAndPrintsNothing) {
  Result result = RunTool({"check", kPage, kTemplate});
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.output, IsEmpty());
}

TEST_F(AgentsMdMainTest, CheckRefusesAnotherPage) {
  ASSERT_THAT(WriteStringToFile(kPage, "# Other rules\n"), IsOk());
  Result result = RunTool({"check", kPage, kTemplate});
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.output,
              HasSubstr("/tmp/AGENTS.md is not the page its template"));
}

TEST_F(AgentsMdMainTest, AFileThatCannotBeReadExitsOne) {
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{kMissing},
        {kTemplate, kMissing},
        {"check", kMissing, kTemplate},
        {"check", kPage, kMissing}}) {
    Result result = RunTool(arguments);
    EXPECT_EQ(result.exit_code, 1);
    EXPECT_THAT(result.output, HasSubstr(kMissing));
  }
}

TEST_F(AgentsMdMainTest, NoArgumentsExitOneWithTheUsage) {
  Result result = RunTool({});
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.output,
              HasSubstr("usage: agents_md [check PAGE] TEMPLATE FILE..."));
}

}  // namespace
}  // namespace dcfs
