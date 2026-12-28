// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/bazel, the script that Bazelisk runs in Bazel's place, over a Bazel
// that prints how it was started (print_launch.cc).
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::MatchesRegex;
using ::testing::Not;
using ::testing::StartsWith;

using Variables = std::vector<std::pair<std::string, std::string>>;
using Words = std::vector<std::string>;

constexpr std::string_view kPinned = "/.cache/dcfs/bazelisk-v1.29.0";

class BazelScriptTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_,
        ScriptNewDirectory(
            ::testing::UnitTest::GetInstance()->current_test_info()->name()));
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/MODULE.bazel"), ""),
                IsOk());
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/dcfs/a.cc"), ""), IsOk());
  }

  // What Bazelisk sets for tools/bazel, in a lane.
  Variables Environment() const {
    return {{"BAZEL_REAL", ScriptPathFromEnv("PRINT_LAUNCH")},
            {"BAZELISK_SKIP_WRAPPER", "true"},
            {"CLAUDE_CODE_REMOTE", ""},
            {"GITHUB_ACTIONS", ""},
            {"HISTORY_GATE_JUDGE", ""},
            {"HOME", root_}};
  }

  // Runs tools/bazel with `args`, with `variables` besides those of a lane.
  ScriptOutcome Run(const Words &args, const Variables &variables = {}) {
    Variables environment = Environment();
    environment.insert(environment.end(), variables.begin(), variables.end());
    absl::StatusOr<ScriptOutcome> outcome =
        RunScript(ScriptPathFromEnv("BAZEL_SCRIPT"), args,
                  {.directory = directory_.empty() ? root_ : directory_,
                   .environment = environment});
    if (!outcome.ok()) {
      ADD_FAILURE() << outcome.status();
      return {};
    }
    return *std::move(outcome);
  }

  // The words that Bazel gets.
  Words Started(const Words &args, const Variables &variables = {}) {
    ScriptOutcome run = Run(args, variables);
    EXPECT_EQ(run.exit_code, 0) << run.output;
    Words words;
    for (std::string_view line :
         absl::StrSplit(run.output, '\n', absl::SkipEmpty())) {
      if (!absl::StartsWith(line, "BAZEL") &&
          !absl::StartsWith(line, "tools/bazel: ")) {
        words.emplace_back(line);
      }
    }
    return words;
  }

  // A directory whose program `name` is print_launch, first on PATH.
  std::string PathWith(std::string_view name) {
    std::string directory = absl::StrCat(root_, "/path");
    EXPECT_THAT(MakeDirectory(directory), IsOk());
    EXPECT_THAT(syscalls::symlink(ScriptPathFromEnv("PRINT_LAUNCH"),
                                  absl::StrCat(directory, "/", name)),
                IsOk());
    return absl::StrCat(directory, ":", ScriptEnv("PATH"));
  }

  void Git(const Words &args) {
    Words words = {"git", "-c", "user.name=a", "-c", "user.email=a"};
    words.insert(words.end(), args.begin(), args.end());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunScript("/usr/bin/env", words,
                                                      {.directory = root_}));
    ASSERT_EQ(run.exit_code, 0) << run.output;
  }

  std::string root_;       // a workspace, and the home
  std::string directory_;  // where Run starts, or empty for root_
};

TEST_F(BazelScriptTest, ACommandThatBuildsNothingIsLeftAlone) {
  EXPECT_THAT(Started({"query", "//a:b + //c"}),
              ElementsAre("query", "//a:b + //c"));
  EXPECT_THAT(Started({"--nobatch", "info", "output_base"}),
              ElementsAre("--nobatch", "info", "output_base"));
  EXPECT_THAT(Started({"--version"}), ElementsAre("--version"));
  EXPECT_THAT(Started({}), IsEmpty());
}

TEST_F(BazelScriptTest, ATestLimitIsRefused) {
  for (const Words &args :
       {Words{"test", "--test_timeout=9", "//a"},
        Words{"test", "--test_timeout", "9", "//a"},
        Words{"--nobatch", "coverage", "//a", "--test_timeout=9"}}) {
    ScriptOutcome run = Run(args);
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, StartsWith("tools/bazel: --test_timeout makes"));
    EXPECT_THAT(run.output, HasSubstr("; fix: "));
  }
}

TEST_F(BazelScriptTest, ATestLimitThatSharesNothingIsTaken) {
  for (std::string_view uncached :
       {"--nocache_test_results", "--cache_test_results=no"}) {
    Words args = {"test", "--test_timeout=9", std::string(uncached), "//a"};
    EXPECT_THAT(Started(args), Contains("--test_timeout=9"));
  }
  EXPECT_THAT(Started({"build", "--test_timeout=9"}),
              Contains("--test_timeout=9"));
  EXPECT_THAT(Started({"run", "//a", "--", "--test_timeout=9"}),
              Contains("--test_timeout=9"));
}

TEST_F(BazelScriptTest, CoverageHasAnOutputBaseOfItsOwn) {
  Words words = Started({"--nobatch", "coverage", "//a"});
  ASSERT_GE(words.size(), 5);
  EXPECT_EQ(words[0], "--nobatch");
  EXPECT_EQ(words[1], "--max_idle_secs=5400");
  EXPECT_THAT(words[2], MatchesRegex(absl::StrCat("--output_base=", root_,
                                                  "/.cache/bazel/_bazel_[^/]+/"
                                                  "[0-9a-f]+-coverage")));
  EXPECT_EQ(words[3], "coverage");
  EXPECT_EQ(words[4], "--symlink_prefix=bazel-coverage-");
  // The base is the workspace's, wherever in it the command starts.
  directory_ = absl::StrCat(root_, "/dcfs");
  EXPECT_THAT(Started({"coverage", "//a"}), Contains(words[2]));
}

TEST_F(BazelScriptTest, ASanitizerHasAnOutputBaseOfItsOwn) {
  for (const Words &args : {Words{"test", "--config=asan", "//a"},
                            Words{"build", "//a", "--config=ubsan"},
                            Words{"test", "//a", "--config=tsan"},
                            Words{"test", "--config", "msan", "//a"}}) {
    Words words = Started(args);
    EXPECT_THAT(words, Contains("--max_idle_secs=900"));
    EXPECT_THAT(words, Contains(EndsWith("-sanitizer")));
    EXPECT_THAT(words, Contains("--symlink_prefix=bazel-sanitizer-"));
    EXPECT_THAT(Run(args).output, HasSubstr("links are bazel-sanitizer-*"));
  }
}

TEST_F(BazelScriptTest, OtherBuildsKeepTheirOutputBase) {
  Words asan = {"test", "--config=asan", "//a"};
  for (const Words &words : {Started(asan, {{"GITHUB_ACTIONS", "true"}}),
                             Started({"test", "--config=asan_fast", "//a"}),
                             Started({"run", "//a", "--", "--config=asan"})}) {
    EXPECT_THAT(words, Not(Contains(StartsWith("--output_base="))));
    EXPECT_THAT(words, Not(Contains(StartsWith("--symlink_prefix="))));
  }
  Words named = Started({"--output_base=/b", "coverage", "//a"});
  ASSERT_GE(named.size(), 2);
  EXPECT_EQ(named[0], "--output_base=/b");
  EXPECT_EQ(named[1], "coverage");
}

// The script cannot tell which startup options take the next word, so it takes
// that word for the command, and leaves the rest to Bazel.
TEST_F(BazelScriptTest, AStartupOptionKeepsAValueAfterASpace) {
  for (const Words &args :
       {Words{"--bazelrc", "/a.bazelrc", "test", "--config=asan", "//a"},
        Words{"--bazelrc", "/a.bazelrc", "coverage", "//a"},
        Words{"--output_base", "/b", "build", "--config=ubsan", "//a"}}) {
    EXPECT_THAT(Started(args), ElementsAreArray(args));
  }
}

TEST_F(BazelScriptTest, ABuildSaysWhatRunsIt) {
  struct Source {
    Variables variables;
    std::string_view tag;
  };
  for (const Source &source :
       {Source{.variables = {}, .tag = "lane"},
        Source{.variables = {{"CLAUDE_CODE_REMOTE", "true"}}, .tag = "cloud"},
        Source{.variables = {{"CLAUDE_CODE_REMOTE", "true"},
                             {"HISTORY_GATE_JUDGE", "1"}},
               .tag = "gate"},
        Source{.variables = {{"HISTORY_GATE_JUDGE", "1"},
                             {"GITHUB_ACTIONS", "true"}},
               .tag = "github"},
        // The presubmit on BuildBuddy's own machine (buildbuddy.yaml).
        Source{.variables = {{"HISTORY_GATE_JUDGE", "1"},
                             {"BUILDBUDDY_ACTION_NAME", "//:presubmit"}},
               .tag = "buildbuddy"}}) {
    for (std::string_view command : {"build", "coverage", "run", "test"}) {
      EXPECT_THAT(Started({std::string(command), "//a"}, source.variables),
                  Contains(absl::StrCat("--build_metadata=TAGS=", source.tag)));
    }
  }
}

TEST_F(BazelScriptTest, ABuildSaysItsCommitAndBranch) {
  Git({"init", "-q", "-b", "topic"});
  // Before the first commit there is neither.
  EXPECT_THAT(Started({"build"}), Not(Contains(HasSubstr("COMMIT_SHA"))));
  Git({"commit", "-q", "--allow-empty", "-m", "a"});
  Words words = Started({"build", "//a"});
  EXPECT_THAT(words,
              Contains(MatchesRegex("--build_metadata=COMMIT_SHA=[0-9a-f]+")));
  EXPECT_THAT(words, Contains("--build_metadata=BRANCH_NAME=topic"));
  // GitHub's environment says both.
  EXPECT_THAT(Started({"build"}, {{"GITHUB_ACTIONS", "true"}}),
              Not(Contains(HasSubstr("COMMIT_SHA"))));
  Git({"checkout", "-q", "--detach"});
  words = Started({"build", "//a"});
  EXPECT_THAT(words, Contains(HasSubstr("COMMIT_SHA")));
  EXPECT_THAT(words, Not(Contains(HasSubstr("BRANCH_NAME"))));
}

TEST_F(BazelScriptTest, ABuildYieldsAndAProgramThatRunStartsDoesNot) {
  Variables path = {{"PATH", PathWith("nice")}};
  EXPECT_THAT(Run({"test", "//a"}, path).output, HasSubstr("\n-n\n10\n/"));
  EXPECT_THAT(Run({"run", "//a"}, path).output, Not(HasSubstr("-n\n10")));
}

// A server keeps the priority of the command that started it, for every build
// after it.
TEST_F(BazelScriptTest, RunStartsAServerThatYields) {
  std::string log = absl::StrCat(root_, "/log");
  ASSERT_THAT(ScriptWriteFile(log, ""), IsOk());
  Started({"--nobatch", "run", "//a"},
          {{"PATH", PathWith("nice")}, {"LAUNCH_LOG", log}});
  EXPECT_THAT(ScriptReadFile(log),
              IsOkAndHolds(MatchesRegex(
                  "-n 10 [^\n]*print_launch --nobatch info server_pid\n"
                  "--nobatch run [^\n]*//a\n")));
}

// Ctrl-C while another command keeps the server busy.
TEST_F(BazelScriptTest, AnInterruptedRunStartsNothing) {
  constexpr int kInterrupted = 8;
  std::string log = absl::StrCat(root_, "/log");
  ASSERT_THAT(ScriptWriteFile(log, ""), IsOk());
  ScriptOutcome run =
      Run({"run", "//a"}, {{"LAUNCH_INTERRUPTED", "1"}, {"LAUNCH_LOG", log}});
  EXPECT_EQ(run.exit_code, kInterrupted);
  EXPECT_THAT(ScriptReadFile(log), IsOkAndHolds("info server_pid\n"));
}

// A Bazel server lives on, and would hold a lock or a pipe of the caller.
TEST_F(BazelScriptTest, BazelGetsNoOpenFileOfTheCaller) {
  for (std::string_view command : {"info", "build", "run"}) {
    ASSERT_OK_AND_ASSIGN(
        ScriptOutcome run,
        RunScript("/bin/sh",
                  {"-c", "exec 7</dev/null; exec \"$@\"", "sh",
                   ScriptPathFromEnv("BAZEL_SCRIPT"), std::string(command)},
                  {.directory = root_, .environment = Environment()}));
    EXPECT_EQ(run.exit_code, 0);
    EXPECT_THAT(run.output, HasSubstr(command));
    EXPECT_THAT(run.output, HasSubstr("BAZEL has descriptor 7: 0\n"));
  }
}

TEST_F(BazelScriptTest, AProgramThatRunStartsMayStartBazelAnew) {
  EXPECT_THAT(Run({"run", "//a"}).output,
              StartsWith("BAZEL_REAL=\nBAZELISK_SKIP_WRAPPER=\n"));
}

// Started by itself, the script runs the pinned Bazelisk, which must not start
// it again.
TEST_F(BazelScriptTest, ByItselfItRunsThePinnedBazelisk) {
  std::string pinned = absl::StrCat(root_, kPinned);
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(pinned, ".note"), ""), IsOk());
  ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("PRINT_LAUNCH"), pinned),
              IsOk());
  for (std::string_view command : {"info", "run"}) {
    EXPECT_THAT(Run({std::string(command)},
                    {{"BAZEL_REAL", ""}, {"BAZELISK_SKIP_WRAPPER", ""}})
                    .output,
                StartsWith("BAZEL_REAL=\nBAZELISK_SKIP_WRAPPER=true\n"));
  }
}

TEST_F(BazelScriptTest, ADownloadThatIsNotThePinIsNotRun) {
  ScriptOutcome run =
      Run({"info"}, {{"BAZEL_REAL", ""}, {"PATH", PathWith("curl")}});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("FAILED"));
  EXPECT_THAT(run.output, Not(HasSubstr("BAZEL_REAL")));
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome left,
      RunScript("/usr/bin/env", {"ls", absl::StrCat(root_, "/.cache/dcfs")}));
  EXPECT_EQ(left.output, "");
}

}  // namespace
}  // namespace dcfs
