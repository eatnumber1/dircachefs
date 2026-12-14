// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the test-first command's behaviour (tools/test_first_cli.h): exit
// codes, usage, --workspace and the text it prints, over a scripted runner.
#include "tools/test_first_cli.h"

#include <fcntl.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_first.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// The test graph and test list of the slice: //dcfs:x_test has the file in its
// srcs.
constexpr char kGraph[] =
    "    <rule class=\"x\" location=\"l\" name=\"//dcfs:x_test\">\n"
    "        <list name=\"srcs\">\n"
    "            <label value=\"//dcfs:x_test.cc\"/>\n"
    "        </list>\n"
    "        <rule-input name=\"//dcfs:x_test.cc\"/>\n"
    "    </rule>\n";
constexpr char kList[] = "//dcfs:x_test\n";

// An empty file named `name` in a new directory: the command makes its flags'
// paths absolute, so they must exist, and the runner answers for what `cat`
// would read.
std::string Touch(std::string_view name, std::string_view directory) {
  std::string path = absl::StrCat(directory, "/", name);
  EXPECT_THAT(backing::Openat(DirFd::Cwd(), path, O_CREAT | O_WRONLY, 0644),
              IsOk());
  return path;
}

// Answers the commands of one slice: the first commit adds
// dcfs/x_test.cc (or changes `touched`), //dcfs:x_test fails there and passes
// at the last commit.
class SliceRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    calls.push_back(absl::StrJoin(argv, " "));
    if (cwd_at_first_call.empty()) {
      ASSIGN_OR_RETURN(cwd_at_first_call, syscalls::getcwd());
    }
    if (std::optional<CommandResult> git = Git(argv)) return *git;
    if (std::optional<CommandResult> bazel = Bazel(argv)) return *bazel;
    if (argv[0] == "cat") {
      if (unreadable) return CommandResult{.exit_code = 1, .output = "EIO"};
      return CommandResult{.output =
                               argv[1].ends_with("graph.xml") ? graph : list};
    }
    return CommandResult{};  // merge-base, cat-file
  }

  // The answer of git to `argv`, or none for a command it does not answer.
  std::optional<CommandResult> Git(std::span<const std::string> argv) {
    if (argv[0] != "git") return std::nullopt;
    // `git -c key=value VERB`: the verb follows the setting.
    constexpr size_t kVerbAfterSetting = 3;
    const std::string &verb =
        argv[1] == "-c" ? argv[kVerbAfterSetting] : argv[1];
    if (verb == "status") return CommandResult{};
    if (verb == "rev-parse" && argv[2] == "--abbrev-ref") {
      return CommandResult{.output = "main\n"};
    }
    if (verb == "rev-parse" && argv[2] == "--show-toplevel") {
      return CommandResult{.output = "/ws\n"};
    }
    if (verb == "rev-parse") {
      // The revision of `git rev-parse --verify REV`, as the check asks for it.
      constexpr size_t kRevisionArg = 3;
      return CommandResult{
          .output = argv[kRevisionArg].starts_with("A") ? "aaaa" : "bbbb"};
    }
    if (verb == "diff-tree") return CommandResult{.output = touched};
    if (verb == "diff") return CommandResult{.output = code};
    if (verb == "checkout") {
      head = argv.back();
      return CommandResult{};
    }
    return std::nullopt;
  }

  // `python3 -I GATE bazel test ...`: the tool never runs `bazel` itself.
  std::optional<CommandResult> Bazel(std::span<const std::string> argv) const {
    constexpr size_t kBazelArg = 3;
    constexpr size_t kCommandArg = 4;
    if (argv.size() <= kCommandArg || argv[0] != "python3" || argv[1] != "-I" ||
        argv[kBazelArg] != "bazel" ||
        (argv[kCommandArg] != "test" && argv[kCommandArg] != "query")) {
      return std::nullopt;
    }
    if (argv[kCommandArg] == "query") {
      return CommandResult{.exit_code = query_exit, .output = query_output};
    }
    if (head != "aaaa") {
      return CommandResult{.output = "//dcfs:x_test PASSED in 1s\n"};
    }
    return CommandResult{.exit_code = first_exit, .output = first_output};
  }

  std::string touched = "A\tdcfs/x_test.cc\n";
  std::string code;  // what `git diff` of the commits after the first lists
  std::string graph = kGraph;
  std::string list = kList;
  std::string first_output = "//dcfs:x_test FAILED in 1s\n";
  int query_exit = 0;  // of a `bazel query`, which prints query_output
  std::string query_output;
  int first_exit = kBazelTestsFailed;  // of Bazel's run at the first commit
  bool unreadable = false;             // `cat` of the graph files fails
  std::string head;
  std::vector<std::string> calls;
  std::string cwd_at_first_call;
};

constexpr int kQueryFailed = 7;  // Bazel's exit of a failed query

// The line the log puts over the output of the `bazel test` the check runs.
constexpr char kTestCommand[] =
    "$ bazel test --keep_going --test_output=errors --color=no --curses=no "
    "//dcfs:x_test\n";

ToolArgs Slice() {
  absl::StatusOr<std::string> directory =
      syscalls::mkdtemp("/tmp/test-first-cli.XXXXXX");
  EXPECT_THAT(directory, IsOk());
  return {.first = "A",
          .last = "B",
          .test_graph = Touch("graph.xml", *directory),
          .test_list = Touch("list.txt", *directory),
          .bazel_gate = Touch("bazel_gate.py", *directory)};
}

TEST(RunToolTest, AnAcceptedSliceExitsZeroAndPrintsTheReport) {
  SliceRunner runner;
  const ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.out, HasSubstr("test-first: ACCEPTED"));
  EXPECT_THAT(result.out, HasSubstr("  failing: //dcfs:x_test"));
  EXPECT_THAT(result.err, IsEmpty());
}

// A slice with a second test, //dcfs:y_test, that passes at the first commit
// beside x_test, which fails.
SliceRunner TwoTestSlice() {
  SliceRunner runner;
  runner.touched = "A\tdcfs/x_test.cc\nA\tdcfs/y_test.cc\n";
  runner.graph = absl::StrCat(
      kGraph,
      "    <rule class=\"x\" location=\"l\" name=\"//dcfs:y_test\">\n"
      "        <list name=\"srcs\">\n"
      "            <label value=\"//dcfs:y_test.cc\"/>\n"
      "        </list>\n"
      "        <rule-input name=\"//dcfs:y_test.cc\"/>\n"
      "    </rule>\n");
  runner.list = "//dcfs:x_test\n//dcfs:y_test\n";
  runner.first_output =
      "//dcfs:x_test FAILED in 1s\n//dcfs:y_test PASSED in 1s\n";
  return runner;
}

TEST(RunToolTest, TestsOnlyFilesReachTheCheckAndNeedNotFail) {
  SliceRunner refused_runner = TwoTestSlice();
  EXPECT_EQ(RunTool(Slice(), refused_runner).exit_code, 3);
  SliceRunner runner = TwoTestSlice();
  ToolArgs args = Slice();
  args.tests_only_files = {"dcfs/y_test.cc"};
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 0) << result.out << result.err;
}

TEST(RunToolTest, BazelsOutputOfTheFirstRunIsAppendedToTheLog) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.bazel_log = absl::StrCat(args.test_list, ".log");
  ASSERT_EQ(RunTool(args, runner).exit_code, 0);
  ASSERT_EQ(RunTool(args, runner).exit_code, 0);
  ASSERT_OK_AND_ASSIGN(std::string log,
                       testonly::ReadFileToString(args.bazel_log));
  std::string once = absl::StrCat(kTestCommand, "//dcfs:x_test FAILED in 1s\n");
  EXPECT_EQ(log, absl::StrCat(once, once));
}

TEST(RunToolTest, BazelsOutputIsKeptWhenTheRunEndsWithNoVerdict) {
  SliceRunner runner;
  // The build fails, no target has a line, and the one failed action says
  // nothing of the tree: the question has no verdict, after Bazel ran.
  runner.first_exit = 1;
  runner.first_output =
      "ERROR: /ws/dcfs/BUILD:1:1: Executing genrule //dcfs:g failed: "
      "(Exit 1): bash failed: boom\n";
  ToolArgs args = Slice();
  args.question_mode = true;
  args.required_files = {"dcfs/x_test.cc"};
  args.bazel_log = absl::StrCat(args.test_list, ".log");
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2) << result.out << result.err;
  EXPECT_THAT(result.err, HasSubstr("left without a verdict"));
  EXPECT_THAT(testonly::ReadFileToString(args.bazel_log),
              absl_testing::IsOkAndHolds(
                  absl::StrCat(kTestCommand, runner.first_output)));
}

TEST(RunToolTest, TheFullOutputOfAFailedQueryIsKeptWhenItEndsWithNoVerdict) {
  SliceRunner runner;
  runner.query_exit = kQueryFailed;
  runner.query_output =
      "WARNING: a harmless warning\nERROR: the query broke\ndetail line\n";
  ToolArgs args = Slice();
  args.question_mode = true;
  args.required_files = {"dcfs/x_test.cc"};
  args.bazel_log = absl::StrCat(args.test_list, ".log");
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2) << result.out << result.err;
  EXPECT_THAT(result.err, HasSubstr("bazel query"));
  EXPECT_THAT(testonly::ReadFileToString(args.bazel_log),
              absl_testing::IsOkAndHolds(HasSubstr(runner.query_output)));
}

TEST(RunToolTest, ACheckFailureAndAnUnwritableLogAreBothReported) {
  SliceRunner runner;
  runner.first_exit = 1;
  runner.first_output =
      "ERROR: /ws/dcfs/BUILD:1:1: Executing genrule //dcfs:g failed: "
      "(Exit 1): bash failed: boom\n";
  ToolArgs args = Slice();
  args.question_mode = true;
  args.required_files = {"dcfs/x_test.cc"};
  args.bazel_log = "/nonexistent-directory/bazel.log";
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err,
              testing::ContainsRegex("left without a verdict.*cannot write "
                                     "/nonexistent-directory"));
}

TEST(RunToolTest, ALogThatCannotBeWrittenIsNoVerdict) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.bazel_log = "/nonexistent-directory/bazel.log";
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("cannot write /nonexistent-directory"));
}

TEST(RunToolTest, FixesTestsOfASliceWithNoTestFileRunAloneAtTheFirstCommit) {
  SliceRunner runner;
  runner.touched = "";
  ToolArgs args = Slice();
  args.fixes_test = {"//dcfs:x_test"};
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 0) << result.out << result.err;
  EXPECT_THAT(runner.calls, Contains("git checkout -q --detach aaaa"));
  EXPECT_THAT(runner.calls, Not(Contains("git checkout -q --detach bbbb")));
}

TEST(RunToolTest, ASliceRunsNothingAtTheLastCommit) {
  SliceRunner runner;
  ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 0) << result.out << result.err;
  EXPECT_THAT(runner.calls, Not(Contains("git checkout -q --detach bbbb")));
}

TEST(RunToolTest, ARejectedSliceExitsThree) {
  SliceRunner runner;
  runner.touched = "M\tdcfs/x.cc\n";
  const ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 3);
  EXPECT_THAT(result.out, HasSubstr("test-first: REJECTED"));
}

TEST(RunToolTest, ACheckThatCannotBeMadeExitsTwoAndSaysWhy) {
  class Broken : public CommandRunner {
   public:
    absl::StatusOr<CommandResult> Run(std::span<const std::string>) override {
      return InternalErrorBuilder() << "no git here";
    }
  } runner;
  const ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("no git here"));
  EXPECT_THAT(result.out, IsEmpty());
}

TEST(RunToolTest, MissingRevisionsAreAUsageErrorBeforeAnyCommandRuns) {
  SliceRunner runner;
  const ToolResult result = RunTool({.first = "A", .test_graph = "g"}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("usage: test_first_tool --first=REV"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, TheTestGraphIsReadFromTheFilesNotFromBazel) {
  SliceRunner runner;
  ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(runner.calls, testing::Contains(testing::StartsWith("cat ")));
  EXPECT_THAT(runner.calls,
              testing::Not(testing::Contains(HasSubstr(" bazel query"))));
}

TEST(RunToolTest, ATestGraphFileThatDoesNotExistExitsTwoWithoutRunning) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.test_graph = "/nonexistent-graph.xml";
  ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("/nonexistent-graph.xml"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, ATestListFileThatCannotBeReadExitsTwoWithoutChecking) {
  SliceRunner runner;
  runner.unreadable = true;
  ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("cannot read"));
  EXPECT_THAT(result.err, HasSubstr("EIO"));
  EXPECT_THAT(runner.calls,
              testing::Not(testing::Contains(testing::StartsWith("git "))));
}

TEST(RunToolTest, ARunnerThatCannotRunCatExitsTwo) {
  class NoCat : public CommandRunner {
   public:
    absl::StatusOr<CommandResult> Run(std::span<const std::string>) override {
      return InternalErrorBuilder() << "no cat here";
    }
  } runner;
  ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("no cat here"));
}

TEST(RunToolTest, MissingGraphFilesAreAUsageErrorBeforeAnyCommandRuns) {
  SliceRunner runner;
  ToolResult result = RunTool({.first = "A", .last = "B"}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("--test_graph=FILE --test_list=FILE"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, EachRequiredArgumentIsCheckedBeforeAnyCommandRuns) {
  for (const ToolArgs &args :
       {ToolArgs{.last = "B",
                 .test_graph = "g",
                 .test_list = "l",
                 .bazel_gate = "b"},
        ToolArgs{
            .first = "A", .last = "B", .test_graph = "g", .bazel_gate = "b"},
        ToolArgs{
            .first = "A", .last = "B", .test_graph = "g", .test_list = "l"}}) {
    SliceRunner runner;
    ToolResult result = RunTool(args, runner);
    EXPECT_EQ(result.exit_code, 2);
    EXPECT_THAT(result.err, HasSubstr("usage: test_first_tool"));
    EXPECT_THAT(runner.calls, IsEmpty());
  }
}

TEST(RunToolTest, ACheckFailureAfterReadingTheGraphIsNoVerdict) {
  SliceRunner runner;
  // The file reads succeed, then Check rejects the unreadable git diff.
  runner.touched = "not a name-status record\n";
  ToolResult result = RunTool(Slice(), runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("unreadable line"));
  EXPECT_THAT(result.out, IsEmpty());
  EXPECT_THAT(runner.calls, testing::Contains("git status --porcelain"));
}

TEST(RunToolTest, BazelFlagsReachBazelTest) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.bazel_flags = {"--config=fast", "--keep_state_after_build"};
  ASSERT_EQ(RunTool(args, runner).exit_code, 0);
  EXPECT_THAT(runner.calls,
              testing::Contains(HasSubstr("--config=fast "
                                          "--keep_state_after_build")));
}

TEST(RunToolTest, WorkspaceIsTheDirectoryTheCommandsRunIn) {
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       syscalls::mkdtemp("/tmp/workspace.XXXXXX"));
  ASSERT_OK_AND_ASSIGN(std::string real, syscalls::realpath(dir));
  SliceRunner runner;
  ToolArgs args = Slice();
  args.workspace = dir;
  EXPECT_EQ(RunTool(args, runner).exit_code, 0);
  EXPECT_EQ(runner.cwd_at_first_call, real);
  EXPECT_THAT(syscalls::chdir("/"), IsOk());
}

TEST(RunToolTest, AWorkspaceThatCannotBeEnteredExitsTwoWithoutRunning) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.workspace = "/nonexistent-workspace";
  const ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("/nonexistent-workspace"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, NonTestFilesPrintsThemAndNeedsNoGraphNorLast) {
  SliceRunner runner;
  runner.touched = "A\tdcfs/x_test.cc\nM\tdcfs/x.cc\nM\tREADME.md\n";
  ToolResult result = RunTool({.first = "A", .non_test_files = true}, runner);
  EXPECT_EQ(result.exit_code, 0) << result.err;
  EXPECT_EQ(result.out, "dcfs/x.cc\nREADME.md\n");
  EXPECT_THAT(runner.calls,
              testing::Not(testing::Contains(testing::StartsWith("python3 "))));
}

TEST(RunToolTest, FileSidesPrintsTheSideAndPathOfEachFileAndRunsNoBazel) {
  SliceRunner runner;
  runner.touched = "A\tdcfs/x_test.cc\nM\ttest/qemu/scripts/run-qemu.sh\n";
  ToolResult result = RunTool({.first = "A", .file_sides = true}, runner);
  EXPECT_EQ(result.exit_code, 0) << result.err;
  EXPECT_EQ(result.out,
            "test source\tdcfs/x_test.cc\n"
            "harness code\ttest/qemu/scripts/run-qemu.sh\n");
  EXPECT_THAT(runner.calls,
              testing::Not(testing::Contains(testing::StartsWith("python3 "))));
}

// The trees a guest script is judged by are the range's: the tip and the base.
TEST(RunToolTest, FileSidesReadsTheTreesItIsGiven) {
  SliceRunner runner;
  runner.touched = "M\ttest/qemu/guest/atime.sh\nD\ttest/qemu/guest/old.sh\n";
  ToolResult result = RunTool(
      {.first = "A", .tip = "TIPREV", .base = "BASEREV", .file_sides = true},
      runner);
  EXPECT_EQ(result.exit_code, 0) << result.err;
  EXPECT_THAT(runner.calls,
              testing::Contains(testing::HasSubstr(" TIPREV -- ")));
  EXPECT_THAT(runner.calls,
              testing::Contains(testing::HasSubstr(" BASEREV -- ")));
}

// The question mode: only the required files are judged, the rest is the tip's.
TEST(RunToolTest, RequiredFilesAreTheOnlyFilesJudged) {
  SliceRunner without;
  without.touched = "M\tdcfs/x_test.cc\nM\tdcfs/foo.cc\n";
  EXPECT_THAT(RunTool(Slice(), without).out,
              testing::HasSubstr("dcfs/foo.cc, which is not a test file"));
  SliceRunner with;
  with.touched = without.touched;
  ToolArgs args = Slice();
  args.question_mode = true;
  args.required_files = {"dcfs/x_test.cc"};
  EXPECT_THAT(RunTool(args, with).out,
              testing::Not(testing::HasSubstr("not a test file")));
}

TEST(RunToolTest, FileSidesWithoutFirstIsAUsageError) {
  SliceRunner runner;
  ToolResult result = RunTool({.file_sides = true}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("usage: test_first_tool"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

TEST(RunToolTest, NonTestFilesWithoutFirstIsAUsageError) {
  SliceRunner runner;
  ToolResult result = RunTool({.non_test_files = true}, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("usage: test_first_tool"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

// A first commit that changes a BUILD file too, so that buildozer is run.
std::string WithBuildFile() {
  return "A\tdcfs/x_test.cc\nM\tdcfs/BUILD.bazel\n";
}

TEST(RunToolTest, BuildozerIsRunByNameFromPathUnlessGivenAPath) {
  SliceRunner runner;
  runner.touched = WithBuildFile();
  EXPECT_EQ(RunTool(Slice(), runner).exit_code, 0);
  EXPECT_THAT(runner.calls,
              testing::Contains(testing::StartsWith("buildozer print ")));
}

// The command started in one directory (where `bazel run` leaves it) with the
// workspace in another.
class BuildozerPathTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(started_in_,
                         syscalls::mkdtemp("/tmp/started-in.XXXXXX"));
    ASSERT_OK_AND_ASSIGN(workspace_,
                         syscalls::mkdtemp("/tmp/workspace.XXXXXX"));
  }

  void TearDown() override {
    EXPECT_THAT(syscalls::chdir("/"), IsOk());
    testonly::RemoveAll(started_in_);
    testonly::RemoveAll(workspace_);
  }

  std::string started_in_;
  std::string workspace_;
};

TEST_F(BuildozerPathTest, IsAbsoluteBeforeTheWorkspaceIsEntered) {
  // `bazel run` gives the runfiles path, relative to where the command starts.
  ASSERT_OK_AND_ASSIGN(std::string real, syscalls::realpath(started_in_));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), absl::StrCat(started_in_, "/bz"),
                      O_CREAT | O_WRONLY, 0755));
  ASSERT_THAT(syscalls::chdir(started_in_), IsOk());
  SliceRunner runner;
  runner.touched = WithBuildFile();
  ToolArgs args = Slice();
  args.workspace = workspace_;
  args.buildozer = "./bz";
  EXPECT_EQ(RunTool(args, runner).exit_code, 0);
  EXPECT_THAT(
      runner.calls,
      testing::Contains(testing::StartsWith(absl::StrCat(real, "/bz print "))));
}

TEST(RunToolTest, ABuildozerPathThatDoesNotExistExitsTwoWithoutRunning) {
  SliceRunner runner;
  ToolArgs args = Slice();
  args.buildozer = "/nonexistent-buildozer";
  const ToolResult result = RunTool(args, runner);
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_THAT(result.err, HasSubstr("/nonexistent-buildozer"));
  EXPECT_THAT(runner.calls, IsEmpty());
}

}  // namespace
}  // namespace dcfs::test_first
