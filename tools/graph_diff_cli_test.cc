// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the command does with its files (tools/graph_diff_cli.h).
#include "tools/graph_diff_cli.h"

#include <string>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;

constexpr char kOneTest[] =
    R"({"type":"RULE","rule":{"name":"//a:t","ruleClass":"cc_test"}})"
    "\n";
constexpr char kOtherTest[] =
    R"({"type":"RULE","rule":{"name":"//a:u","ruleClass":"cc_test"}})"
    "\n";

// A file in the test's own directory.
std::string Write(const std::string &name, const std::string &text) {
  std::string path = absl::StrCat(RequiredVariable("TEST_TMPDIR"), "/", name);
  EXPECT_TRUE(WriteStringToFile(path, text).ok());
  return path;
}

TEST(RunGraphDiffTool, AnUnchangedGraphIsAcceptedWithExitZero) {
  std::string graph = Write("same.jsonl", kOneTest);
  GraphDiffToolResult result = RunGraphDiffTool({.base = graph, .tip = graph});
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_EQ(result.out,
            "graph_diff: ACCEPTED\ntests: 1 at base, 1 at tip\nno findings\n");
  EXPECT_THAT(result.err, Eq(""));
}

TEST(RunGraphDiffTool, ATestGoneIsRejectedWithExitThree) {
  GraphDiffToolResult result =
      RunGraphDiffTool({.base = Write("base.jsonl", kOneTest),
                        .tip = Write("tip.jsonl", kOtherTest)});
  EXPECT_EQ(result.exit_code, 3);
  EXPECT_THAT(result.out, HasSubstr("graph_diff: REJECTED"));
  EXPECT_THAT(result.out, HasSubstr("//a:t: it is gone from the graph"));
}

TEST(RunGraphDiffTool, AMissingFlagIsUsageWithExitTwo) {
  GraphDiffToolResult result = RunGraphDiffTool({.base = "x"});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_EQ(result.err, kGraphDiffUsage);
  EXPECT_THAT(RunGraphDiffTool({.tip = "x"}).exit_code, Eq(2));
}

TEST(RunGraphDiffTool, AFileThatCannotBeReadIsNoVerdict) {
  std::string graph = Write("ok.jsonl", kOneTest);
  std::string missing = absl::StrCat(RequiredVariable("TEST_TMPDIR"), "/none");
  GraphDiffToolResult base = RunGraphDiffTool({.base = missing, .tip = graph});
  EXPECT_EQ(base.exit_code, 2);
  EXPECT_THAT(base.err, HasSubstr(missing));
  EXPECT_EQ(base.out, "");
  GraphDiffToolResult tip = RunGraphDiffTool({.base = graph, .tip = missing});
  EXPECT_EQ(tip.exit_code, 2);
  EXPECT_THAT(tip.err, HasSubstr(missing));
}

TEST(RunGraphDiffTool, AFileThatCannotBeReadAfterItsOpenIsNoVerdict) {
  // A directory opens and reads nothing.
  std::string directory = RequiredVariable("TEST_TMPDIR");
  GraphDiffToolResult result =
      RunGraphDiffTool({.base = directory, .tip = directory});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("graph_diff_tool: "));
}

TEST(RunGraphDiffTool, AMalformedGraphIsNoVerdictNamingTheFile) {
  std::string bad = Write("bad.jsonl", kOneTest + std::string("nonsense\n"));
  GraphDiffToolResult result =
      RunGraphDiffTool({.base = Write("ok2.jsonl", kOneTest), .tip = bad});
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err,
              HasSubstr(absl::StrCat(bad,
                                     ": INVALID_ARGUMENT: graph line 2: not a "
                                     "JSON object")));
}

}  // namespace
}  // namespace dcfs
