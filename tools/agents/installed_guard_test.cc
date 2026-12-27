// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Installs the real guard in a made checkout and runs it as the hook does.
#include "tools/agents/installed_guard.h"

#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "simdjson.h"
#include "tools/agents/guard_cases_testonly.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

constexpr int kRefused = 2;
// Where a coverage run gets what the programs cover. It is empty in others.
constexpr std::string_view kProfile = "LLVM_PROFILE_FILE";
constexpr std::string_view kInstall = "tools/bazel run //tools/agents:install";

// A main checkout with the lane lane-7, each with one source of the guard. The
// path has a space, as a person's may.
class InstalledGuardTest : public testing::Test {
 protected:
  void SetUp() override {
    static int checkouts = 0;
    ASSERT_OK_AND_ASSIGN(std::string scratch, ScriptNewDirectory(absl::StrCat(
                                                  "checkout", ++checkouts)));
    main_ = absl::StrCat(scratch, "/main checkout");
    lane_ = absl::StrCat(main_, "/lanes/lane-7");
    labels_ = absl::StrCat(scratch, "/labels");
    for (const std::string &checkout : {main_, lane_}) {
      ASSERT_THAT(ScriptWriteFile(SourceOf(checkout), "int a;\n"), IsOk());
    }
    ASSERT_THAT(ScriptWriteFile(labels_, "//x/y:a.cc\n"), IsOk());
  }

  static std::string SourceOf(std::string_view checkout) {
    return absl::StrCat(checkout, "/x/y/a.cc");
  }

  // `outcome`, or a failure of the test and an exit code that no program has.
  static ScriptOutcome RunOrFailure(absl::StatusOr<ScriptOutcome> outcome) {
    if (outcome.ok()) return *std::move(outcome);
    ADD_FAILURE() << outcome.status();
    return {.exit_code = -1};
  }

  // Runs the installer as `bazel run` does in `workspace`.
  ScriptOutcome Install(const std::string &workspace) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", workspace},
        {std::string(kProfile), ScriptEnv(kProfile)}};
    absl::StatusOr<ScriptOutcome> outcome = RunScript(
        ScriptPathFromEnv("INSTALL"), {ScriptPathFromEnv("GUARD"), labels_},
        {.environment = environment, .replace_environment = true});
    return RunOrFailure(std::move(outcome));
  }

  // Runs a program with `input` in a session of `project`.
  ScriptOutcome Run(std::string_view program,
                    const std::vector<std::string> &args,
                    std::string_view input, const std::string &project) {
    std::string file = absl::StrCat(labels_, ".input");
    EXPECT_THAT(ScriptWriteFile(file, input), IsOk());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"CLAUDE_PROJECT_DIR", project},
        {"HOME", "/home/test"},
        {std::string(kProfile), ScriptEnv(kProfile)},
        {"PATH", path_}};
    absl::StatusOr<ScriptOutcome> outcome =
        RunScript(program, args,
                  {.stdin_file = file,
                   .environment = environment,
                   .replace_environment = true});
    return RunOrFailure(std::move(outcome));
  }

  // Gives `input` to the installed guard in a session of the lane.
  ScriptOutcome RunHook(std::string_view input) {
    return Run(absl::StrCat(main_, "/.guard/bash_guard"), {}, input, lane_);
  }

  struct Hook {
    std::string matcher;
    std::string command;
    std::string on_failure;
  };

  // The one hook before a tool that the repository's settings have.
  static Hook ReadHook() {
    simdjson::dom::parser parser;
    simdjson::dom::element group;
    simdjson::dom::element hook;
    std::string_view matcher;
    std::string_view command;
    std::string_view on_failure;
    simdjson::dom::element settings;
    EXPECT_EQ(parser.load(ScriptPathFromEnv("SETTINGS")).get(settings),
              simdjson::SUCCESS);
    EXPECT_EQ(settings.at_pointer("/hooks/PreToolUse/0").get(group),
              simdjson::SUCCESS);
    EXPECT_EQ(group.at_pointer("/hooks/0").get(hook), simdjson::SUCCESS);
    EXPECT_EQ(group["matcher"].get(matcher), simdjson::SUCCESS);
    EXPECT_EQ(hook["command"].get(command), simdjson::SUCCESS);
    EXPECT_EQ(hook["onFailure"].get(on_failure), simdjson::SUCCESS);
    return {.matcher = std::string(matcher),
            .command = std::string(command),
            .on_failure = std::string(on_failure)};
  }

  // Runs the command of the hook, as Claude Code does with a shell, for
  // `command` in a session of `project`.
  ScriptOutcome RunSettings(std::string_view command,
                            const std::string &project) {
    return Run("/bin/sh", {"-c", ReadHook().command},
               HookInput({.command = command, .directory = project}), project);
  }

  void Git(const std::vector<std::string> &args) {
    std::vector<std::string> words = {"git", "-c", "user.name=a", "-c",
                                      "user.email=a"};
    words.insert(words.end(), args.begin(), args.end());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunScript("/usr/bin/env", words,
                                                      {.directory = lane_}));
    ASSERT_EQ(run.exit_code, 0) << run.output;
  }

  ScriptOutcome Judge(std::string_view command) {
    return RunHook(HookInput({.command = command, .directory = lane_}));
  }

  std::string main_;
  std::string lane_;
  std::string labels_;
  std::string path_ = std::string(ScriptEnv("PATH"));
};

TEST_F(InstalledGuardTest, ALaneInstallsTheGuardOfTheMainCheckout) {
  ScriptOutcome installed = Install(lane_);
  EXPECT_EQ(installed.exit_code, 0) << installed.output;

  ScriptOutcome allowed = Judge("ls");
  EXPECT_EQ(allowed.exit_code, 0);
  EXPECT_THAT(allowed.output, IsEmpty());

  ScriptOutcome refused = Judge("pkill -f bazel");
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output,
              AllOf(HasSubstr("bash_guard: refused: "),
                    HasSubstr("docs/rules/agents/no-pkill-self.md")));
}

TEST_F(InstalledGuardTest, EveryRefusalIsPrinted) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  ScriptOutcome refused =
      Judge(absl::StrCat("cd '", main_, "' && bazel run --config=fast //x"));
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output,
              AllOf(HasSubstr("docs/rules/agents/cd-into-lane.md"),
                    HasSubstr("docs/rules/process/no-bazel-run-fast.md")));
}

// The reminder is JSON on standard output, without a permission decision:
// https://code.claude.com/docs/en/hooks#pretooluse-decision-control
TEST_F(InstalledGuardTest, AKillThatIsAllowedPrintsTheReminder) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  // No process has this number: it is above the kernel's highest,
  // PID_MAX_LIMIT.
  ScriptOutcome allowed = Judge("kill 4194305");
  EXPECT_EQ(allowed.exit_code, 0);
  EXPECT_THAT(allowed.output,
              AllOf(HasSubstr("hookSpecificOutput"), HasSubstr("PreToolUse"),
                    HasSubstr("additionalContext"),
                    HasSubstr("Stop a process only by its exact, checked PID"),
                    Not(HasSubstr("permissionDecision"))));
}

TEST_F(InstalledGuardTest, AnInputThatIsNoJsonIsRefused) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  constexpr size_t kShown = 20;
  // The last is nested deeper than a parser with a stack can go.
  for (const std::string &input :
       {std::string(), std::string("not json"), std::string("\xff"),
        std::string(100'000, '[')}) {
    ScriptOutcome refused = RunHook(input);
    EXPECT_EQ(refused.exit_code, kRefused) << input.substr(0, kShown);
    EXPECT_THAT(refused.output, HasSubstr("bash_guard: refused: "));
  }
}

// Git is asked in the checkout that the command would change.
TEST_F(InstalledGuardTest, AResetIsRefusedWhereItWouldLoseAChange) {
  constexpr std::string_view kReset = "git reset --hard";
  EXPECT_EQ(Install(main_).exit_code, 0);
  EXPECT_EQ(Judge(kReset).exit_code, 0) << "not a repository";

  Git({"init", "-q"});
  Git({"add", "x"});
  Git({"commit", "-q", "-m", "a"});
  EXPECT_EQ(Judge(kReset).exit_code, 0);
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(lane_, "/new"), ""), IsOk());
  EXPECT_EQ(Judge(kReset).exit_code, 0) << "a reset keeps an untracked file";

  ASSERT_THAT(ScriptWriteFile(SourceOf(lane_), "int b;\n"), IsOk());
  ScriptOutcome refused = Judge(kReset);
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output,
              HasSubstr("docs/rules/process/no-reset-hard-dirty.md"));
  Git({"add", "x"});
  EXPECT_EQ(Judge(kReset).exit_code, kRefused);
}

// The hook of .claude/settings.json. A session in a lane, or in the `.gate`
// tree of one, runs the guard of the main checkout: russ, 2026-11-19, "Go ahead
// and make the change yourself". A lane's own may be old or half edited.
TEST_F(InstalledGuardTest, TheHookRunsTheGuardOfTheMainCheckout) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  for (const std::string &project :
       {main_, lane_, absl::StrCat(lane_, ".gate")}) {
    EXPECT_EQ(RunSettings("ls", project).exit_code, 0) << project;
    ScriptOutcome refused = RunSettings("pkill -f bazel", project);
    EXPECT_EQ(refused.exit_code, kRefused) << project;
    EXPECT_THAT(refused.output,
                HasSubstr("docs/rules/agents/no-pkill-self.md"));
  }
}

TEST_F(InstalledGuardTest, WithNoGuardTheHookLetsOnlyTheInstallRun) {
  for (std::string_view command :
       {"tools/bazel run //tools/agents:install",
        "bazel run //tools/agents:install",
        "cd /a/lane && tools/bazel run --config=remote //tools/agents:install",
        "BAZELISK_BASE_URL=https://x/y tools/bazel run "
        "//tools/agents:install"}) {
    ScriptOutcome allowed = RunSettings(command, lane_);
    EXPECT_EQ(allowed.exit_code, 0) << command << "\n" << allowed.output;
    EXPECT_THAT(allowed.output, IsEmpty());
  }
  for (std::string_view command :
       {"ls", "", "echo tools/bazel run //tools/agents:install",
        "tools/bazel run //tools/agents:install; ls",
        "ls; tools/bazel run //tools/agents:install",
        "ls\ntools/bazel run //tools/agents:install",
        "tools/bazel run //x\nls //tools/agents:install",
        "tools/bazel run //tools/agents:guard_main"}) {
    ScriptOutcome refused = RunSettings(command, lane_);
    EXPECT_EQ(refused.exit_code, kRefused) << command;
    EXPECT_THAT(refused.output,
                AllOf(HasSubstr("; fix: "), HasSubstr(kInstall)));
  }
}

// A lane has the settings it was made with. Those from before the guard was C++
// start a Python file of the main checkout (F4110).
TEST_F(InstalledGuardTest, ASessionWithTheOldHookRunsTheNewOne) {
  constexpr std::string_view kOldHook =
      R"(python3 -I "${CLAUDE_PROJECT_DIR%%/lanes/*}"/tools/agents/bash_guard.py)";
  std::string settings = absl::StrCat(main_, "/.claude/settings.json");
  for (const auto &[variable, path] :
       std::vector<std::pair<std::string_view, std::string>>{
           {"OLD_HOOK", absl::StrCat(main_, "/tools/agents/bash_guard.py")},
           {"SETTINGS", settings}}) {
    ASSERT_OK_AND_ASSIGN(std::string text,
                         ReadFileToString(ScriptPathFromEnv(variable)));
    ASSERT_THAT(ScriptWriteFile(path, text), IsOk());
  }
  auto judge = [&](std::string_view command) {
    return Run("/bin/sh", {"-c", std::string(kOldHook)},
               HookInput({.command = command, .directory = lane_}), lane_);
  };

  ScriptOutcome installs = judge(kInstall);
  EXPECT_EQ(installs.exit_code, 0) << installs.output;
  ScriptOutcome refused = judge("ls");
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output, HasSubstr(kInstall));

  EXPECT_EQ(Install(main_).exit_code, 0);
  EXPECT_EQ(judge("ls").exit_code, 0);
  refused = judge("pkill -f bazel");
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output, HasSubstr("docs/rules/agents/no-pkill-self.md"));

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

// A matcher of letters and `|` is a list of whole tool names, and onFailure
// refuses the command if the hook cannot start or takes too long:
// https://code.claude.com/docs/en/hooks
TEST_F(InstalledGuardTest, TheHookIsOnEveryToolThatRunsAShell) {
  Hook hook = ReadHook();
  EXPECT_THAT(absl::StrSplit(hook.matcher, '|'),
              UnorderedElementsAre("Bash", "Monitor"));
  EXPECT_EQ(hook.on_failure, "block");
}

// A rule that changes must not stop every agent until somebody installs it.
TEST_F(InstalledGuardTest, AGuardOfOtherSourcesJudgesAndSaysThatItIsOld) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  ASSERT_THAT(ScriptWriteFile(SourceOf(main_), "int b;\n"), IsOk());

  ScriptOutcome allowed = Judge("ls");
  EXPECT_EQ(allowed.exit_code, 0);
  EXPECT_THAT(allowed.output,
              AllOf(HasSubstr("additionalContext"),
                    HasSubstr("x/y/a.cc has changed"), HasSubstr(kInstall)));
  ScriptOutcome refused = Judge("pkill -f bazel");
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output,
              AllOf(HasSubstr("docs/rules/agents/no-pkill-self.md"),
                    HasSubstr("x/y/a.cc has changed"), HasSubstr(kInstall),
                    Not(HasSubstr("additionalContext"))));

  EXPECT_EQ(Install(main_).exit_code, 0);
  EXPECT_THAT(Judge("ls").output, IsEmpty());
}

TEST_F(InstalledGuardTest, AGuardWithoutItsManifestSaysThatItMayBeOld) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  std::string manifest = absl::StrCat(main_, "/.guard/sources.sha256");
  ASSERT_THAT(ScriptWriteFile(manifest, ""), IsOk());
  EXPECT_THAT(Judge("ls").output, HasSubstr(kInstall));
  RemoveAll(manifest);
  EXPECT_THAT(Judge("ls").output, HasSubstr(kInstall));
  EXPECT_EQ(Judge("pkill -f bazel").exit_code, kRefused);
}

// A lane may be behind the main checkout, or carry a change nobody has read.
TEST_F(InstalledGuardTest, ALaneWithOtherSourcesInstallsNothing) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  ASSERT_THAT(ScriptWriteFile(SourceOf(lane_), "int b;\n"), IsOk());
  ScriptOutcome installed = Install(lane_);
  EXPECT_EQ(installed.exit_code, 1);
  EXPECT_THAT(installed.output, HasSubstr("x/y/a.cc has changed"));
  EXPECT_THAT(Judge("ls").output, IsEmpty());
}

TEST_F(InstalledGuardTest, AnInstallThatCannotBeDoneSaysWhy) {
  for (const std::string &workspace : {std::string(), labels_}) {
    ScriptOutcome installed = Install(workspace);
    EXPECT_EQ(installed.exit_code, 1);
    EXPECT_THAT(installed.output, HasSubstr("install: "));
  }
  // A file is where the guard's directory goes.
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(main_, "/.guard"), ""), IsOk());
  EXPECT_EQ(Install(main_).exit_code, 1);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(ScriptPathFromEnv("INSTALL"), {}));
  EXPECT_THAT(run.output, HasSubstr("usage: install"));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", main_}};
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"/missing", labels_},
        std::vector<std::string>{labels_, "/missing"}}) {
    ASSERT_OK_AND_ASSIGN(run, RunScript(ScriptPathFromEnv("INSTALL"), args,
                                        {.environment = environment}));
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr("/missing"));
  }
}

// Without git nothing says that a reset would lose a change.
TEST_F(InstalledGuardTest, WithNoGitAResetIsAllowed) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  path_ = "/nonexistent";
  EXPECT_EQ(Judge("git reset --hard").exit_code, 0);
  // A file that is no program.
  path_ = main_;
  std::string git = absl::StrCat(path_, "/git");
  constexpr mode_t kProgram = 0755;
  ASSERT_THAT(ScriptWriteFile(git, "x"), IsOk());
  ASSERT_THAT(syscalls::chmod(git, kProgram), IsOk());
  EXPECT_EQ(Judge("git reset --hard").exit_code, 0);
}

TEST_F(InstalledGuardTest, AnInputThatCannotBeReadIsRefused) {
  EXPECT_EQ(Install(main_).exit_code, 0);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome refused,
                       RunScript(absl::StrCat(main_, "/.guard/bash_guard"), {},
                                 {.stdin_file = main_}));
  EXPECT_EQ(refused.exit_code, kRefused);
  EXPECT_THAT(refused.output, HasSubstr("since the guard failed"));
}

TEST(ManifestTest, ListsAFileAsSha256sumDoes) {
  ASSERT_OK_AND_ASSIGN(std::string root, ScriptNewDirectory("manifest"));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root, "/empty"), ""), IsOk());
  std::vector<std::string> paths = {"empty"};
  EXPECT_THAT(ManifestOf(root, paths),
              absl_testing::IsOkAndHolds(
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852"
                  "b855  empty\n"));
  paths = {"empty", "missing"};
  EXPECT_THAT(ManifestOf(root, paths), StatusIs(absl::StatusCode::kNotFound));
  for (std::string_view manifest : {"no manifest", "e3b0c442  missing\n"}) {
    EXPECT_THAT(CheckManifest(root, manifest),
                StatusIs(absl::StatusCode::kFailedPrecondition));
  }
}

}  // namespace
}  // namespace dcfs
