// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The hook of .claude/settings.json runs the command guard of bedrock, whose
// own tests have the rules. No proof, and none tried: the hook is a line of
// shell in a JSON file, and crux-llvm runs neither.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "simdjson.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

constexpr int kRefused = 2;
constexpr std::string_view kInstall =
    "bazel run @bedrock//tools/agents:install";

// The hooks that the file at `path` has.
std::string HooksOf(const std::string &path) {
  simdjson::dom::parser parser;
  simdjson::dom::element file;
  EXPECT_EQ(parser.load(path).get(file), simdjson::SUCCESS);
  simdjson::dom::element hooks;
  EXPECT_EQ(file["hooks"].get(hooks), simdjson::SUCCESS);
  return simdjson::minify(hooks);
}

TEST(HookTest, TheSettingsHaveTheHookOfBedrock) {
  EXPECT_EQ(HooksOf(ScriptPathFromEnv("SETTINGS")),
            HooksOf(ScriptPathFromEnv("HOOK")));
}

// A lane has the settings it was made with. Those from before the guard was C++
// start a Python file of the main checkout (F4110).
TEST(HookTest, ASessionWithTheOldHookRunsTheNewOne) {
  constexpr std::string_view kOldHook =
      R"(python3 -I "${CLAUDE_PROJECT_DIR%%/lanes/*}"/tools/agents/bash_guard.py)";
  ASSERT_OK_AND_ASSIGN(std::string scratch, ScriptNewDirectory("checkout"));
  std::string checkout = absl::StrCat(scratch, "/main checkout");
  std::string worktree = absl::StrCat(checkout, "/lanes/lane-7");
  std::string gitdir = absl::StrCat(checkout, "/.git/worktrees/lane-7");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(worktree, "/.git"),
                              absl::StrCat("gitdir: ", gitdir, "\n")),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(gitdir, "/gitdir"),
                              absl::StrCat(worktree, "/.git\n")),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(gitdir, "/commondir"), "../..\n"),
              IsOk());
  std::string settings = absl::StrCat(checkout, "/.claude/settings.json");
  for (const auto &[variable, path] :
       std::vector<std::pair<std::string_view, std::string>>{
           {"OLD_HOOK", absl::StrCat(checkout, "/tools/agents/bash_guard.py")},
           {"SETTINGS", settings}}) {
    ASSERT_OK_AND_ASSIGN(std::string text,
                         ReadFileToString(ScriptPathFromEnv(variable)));
    ASSERT_THAT(ScriptWriteFile(path, text), IsOk());
  }
  std::string input = absl::StrCat(scratch, "/input");
  auto judge = [&](std::string_view command) {
    EXPECT_THAT(
        ScriptWriteFile(input, absl::StrCat(R"({"tool_name": "Bash", )",
                                            R"("tool_input": {"command": ")",
                                            command, R"("}})")),
        IsOk());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"CLAUDE_PROJECT_DIR", worktree}};
    absl::StatusOr<ScriptOutcome> run =
        RunScript("/bin/sh", {"-c", std::string(kOldHook)},
                  {.stdin_file = input, .environment = environment});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? *std::move(run) : ScriptOutcome{.exit_code = -1};
  };

  ScriptOutcome installs = judge(kInstall);
  EXPECT_EQ(installs.exit_code, 0) << installs.output;
  ScriptOutcome refused = judge("ls");
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output, HasSubstr(kInstall));

  // In the place of the guard, a program that prints what it is given.
  std::string directory = absl::StrCat(checkout, "/.guard");
  ASSERT_THAT(RunScript("/usr/bin/env", {"mkdir", directory}, {}), IsOk());
  ASSERT_THAT(
      RunScript(
          "/usr/bin/env",
          {"ln", "-s", "/bin/cat", absl::StrCat(directory, "/bash_guard")}, {}),
      IsOk());
  ScriptOutcome judged = judge("pkill -f bazel");
  EXPECT_EQ(judged.exit_code, 0);
  EXPECT_THAT(judged.output, HasSubstr("pkill -f bazel"));

  // The second would start itself for ever.
  for (std::string_view text :
       {R"({})", R"({"hooks": {"PreToolUse": [{"hooks": [{"command":
           "python3 -I \"$CLAUDE_PROJECT_DIR\"/../../tools/agents/bash_guard.py"
           }]}]}})"}) {
    ASSERT_THAT(ScriptWriteFile(settings, text), IsOk());
    refused = judge("ls");
    EXPECT_EQ(refused.exit_code, kRefused) << text;
    EXPECT_THAT(refused.output, HasSubstr("the hook failed")) << text;
  }
}

}  // namespace
}  // namespace dcfs
