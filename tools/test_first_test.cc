// SPDX-License-Identifier: MIT
// Unit tests of the test-first check (tools/test_first.h) over a scripted
// runner: no git and no Bazel is run.
#include "tools/test_first.h"

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::test_first {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr char kFirstSha[] = "1111111111111111111111111111111111111111";
constexpr char kLastSha[] = "2222222222222222222222222222222222222222";
constexpr char kParentSha[] = "0000000000000000000000000000000000000000";
// The tests that read the files (a test_suite is expanded by `tests`, so its
// members are intersected with the readers).
constexpr char kQuery[] =
    "tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc "
    "//dcfs:testdata/case.txt))";
// The same for the test sources among them (not the test data).
constexpr char kSourceQuery[] =
    "tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc))";

// The query of a package's rules as BUILD text, which the check reads at the
// parent and at the first commit.
std::string BuildQueryLine(std::string_view package) {
  return absl::StrCat(
      "bazel query --keep_going --output=build --color=no --curses=no //",
      package, ":all");
}

std::string QueryLine(std::string_view expression) {
  return absl::StrCat(
      "bazel query --keep_going --output=label --color=no --curses=no ",
      expression);
}

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A runner that answers the way git and Bazel would for one scripted step
// branch: `answers` maps a command line to its result, and `git checkout`
// moves `head`. `bazel test` answers by the commit checked out.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    const std::string line = absl::StrJoin(argv, " ");
    calls.push_back(line);
    if (line.starts_with("git checkout -q ")) {
      if (failing_checkouts.contains(line)) return Exit(1, "cannot checkout");
      head = argv.back();
      return CommandResult{};
    }
    if (line.starts_with("bazel test ")) {
      if (auto at = test_lines.find(line); at != test_lines.end()) {
        return at->second;
      }
    }
    if (auto at = query_at_head.find(absl::StrCat(head, "|", line));
        at != query_at_head.end()) {
      return at->second;
    }
    if (line.starts_with("bazel test ")) {
      auto found = test_results.find(head);
      if (found == test_results.end()) {
        return InternalErrorBuilder() << "no scripted test result at " << head;
      }
      return found->second;
    }
    auto found = answers.find(line);
    if (found == answers.end()) {
      return InternalErrorBuilder() << "unscripted command: " << line;
    }
    return found->second;
  }

  // The checkouts, in order.
  std::vector<std::string> Checkouts() const {
    std::vector<std::string> out;
    for (const std::string &call : calls) {
      if (call.starts_with("git checkout ")) out.push_back(call);
    }
    return out;
  }

  absl::flat_hash_map<std::string, CommandResult> answers;
  absl::flat_hash_map<std::string, CommandResult> test_results;  // by commit
  // The result of one `bazel test` command line, before `test_results`.
  absl::flat_hash_map<std::string, CommandResult> test_lines;
  // The answer to a command while a commit is checked out ("sha|command"),
  // before `answers`.
  absl::flat_hash_map<std::string, CommandResult> query_at_head;
  absl::flat_hash_set<std::string>
      failing_checkouts;  // the whole `git checkout` line
  std::vector<std::string> calls;
  std::string head = "step-x";
};

// The answers for a clean tree on branch step-x, a slice whose first commit
// adds dcfs/foo_test.cc and dcfs/testdata/case.txt, and the test target
// //dcfs:foo_test; the tests fail at the first commit and pass at the last.
ScriptedRunner HappyRunner() {
  ScriptedRunner r;
  r.answers["git status --porcelain"] = Exit(0, "");
  r.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "step-x\n");
  r.answers["git rev-parse --verify FIRST^{commit}"] = Exit(0, kFirstSha);
  r.answers["git rev-parse --verify LAST^{commit}"] = Exit(0, kLastSha);
  r.answers[std::string("git merge-base --is-ancestor ") + kFirstSha + " " +
            kLastSha] = Exit(0, "");
  r.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                        "--no-renames --root ") +
            kFirstSha] = Exit(0,
                              "A\tdcfs/foo_test.cc\n"
                              "A\tdcfs/testdata/case.txt\n"
                              "M\tdcfs/BUILD.bazel\n");
  r.answers[std::string("git cat-file -e ") + kFirstSha +
            ":dcfs/testdata/BUILD.bazel"] = Exit(128, "");
  r.answers[std::string("git cat-file -e ") + kFirstSha + ":dcfs/BUILD.bazel"] =
      Exit(0, "");
  r.answers[absl::StrCat("git rev-list --parents -n 1 ", kFirstSha)] =
      Exit(0, absl::StrCat(kFirstSha, " ", kParentSha, "\n"));
  r.answers[absl::StrCat("git cat-file -e ", kParentSha, ":dcfs/BUILD.bazel")] =
      Exit(0, "");
  r.answers[BuildQueryLine("dcfs")] = Exit(0, "");
  r.answers[QueryLine(kQuery)] = Exit(0, "//dcfs:foo_test\n");
  r.answers[QueryLine(kSourceQuery)] = Exit(0, "//dcfs:foo_test\n");
  r.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_test                                      FAILED in 9s\n"
           "[  FAILED  ] FooTest.Works (0 ms)\n"
           "[  FAILED  ] 1 test, listed below:\n"
           "[  FAILED  ] FooTest.Works\n");
  r.test_results[kLastSha] = Exit(
      0, "//dcfs:foo_test                                      PASSED in 9s\n");
  return r;
}

TEST(IsTestFileTest, RecognisesTests) {
  EXPECT_TRUE(IsTestFile("dcfs/foo_test.cc"));
  EXPECT_TRUE(IsTestFile("tools/foo_test.py"));
  EXPECT_TRUE(IsTestFile("test/qemu/guest/xattr.sh"));
  EXPECT_TRUE(IsTestFile("test/qemu/foo_test.sh"));
  EXPECT_TRUE(IsTestFile("tools/testdata/a/b.txt"));
  EXPECT_TRUE(IsTestFile("dcfs/testonly/files.cc"));
  EXPECT_TRUE(IsTestFile("formal/known_bugs/atime.cfg"));
  EXPECT_TRUE(IsTestFile("formal/limitations/x.cfg"));
  EXPECT_TRUE(IsTestFile("dcfs/BUILD.bazel"));
}

// Starlark tests: the repository's `*_test.bzl`
// (tools/warnings/flags_test.bzl, test/qemu/refusals_test.bzl), not any .bzl.
TEST(IsTestFileTest, RecognisesStarlarkTestsAndNothingElseStarlark) {
  EXPECT_TRUE(IsTestFile("tools/warnings/flags_test.bzl"));
  EXPECT_TRUE(IsTestFile("flags_test.bzl"));
  EXPECT_TRUE(IsTestFile("dcfs/testonly/helpers.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/flags.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/contest.bzl"));
  EXPECT_FALSE(IsTestFile("tools/warnings/flags_test.bzl.orig"));
}

TEST(IsTestFileTest, RefusesCode) {
  EXPECT_FALSE(IsTestFile("dcfs/foo.cc"));
  EXPECT_FALSE(IsTestFile("dcfs/foo.h"));
  EXPECT_FALSE(IsTestFile("tools/test_first.cc"));
  EXPECT_FALSE(IsTestFile("tools/repo_shape.py"));
  EXPECT_FALSE(IsTestFile("docs/style.md"));
  EXPECT_FALSE(IsTestFile("formal/dcfs.tla"));
  EXPECT_FALSE(IsTestFile("dcfs/contest_runner.cc"));
}

TEST(ParseFailuresTest, GoogleTestNamesOnceEach) {
  EXPECT_THAT(
      ParseFailures("[  FAILED  ] FooTest.Works (0 ms)\n"
                    "[  FAILED  ] 2 tests, listed below:\n"
                    "[  FAILED  ] FooTest.Works\n"
                    "[  FAILED  ] BarTest.Breaks, where GetParam() = 3\n"),
      ElementsAre("FooTest.Works", "BarTest.Breaks"));
}

TEST(ParseFailuresTest, UnittestAndBazelSummary) {
  EXPECT_THAT(ParseFailures("FAIL: test_one (mod.Case.test_one)\n"
                            "ERROR: test_two (mod.Case.test_two)\n"
                            "//tools:thing_test            FAILED in 0.3s\n"
                            "//tools:other_test       TIMEOUT in 60.0s\n"
                            "//tools:good_test        PASSED in 1.0s\n"),
              ElementsAre("mod.Case.test_one", "mod.Case.test_two",
                          "//tools:thing_test", "//tools:other_test"));
}

TEST(ParseFailuresTest, NothingFailedIsEmpty) {
  EXPECT_THAT(ParseFailures("//tools:good_test PASSED in 1.0s\n"), IsEmpty());
}

TEST(CheckTest, AcceptsTestsThatFailFirstAndPassLast) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_EQ(report.at_first.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_first.failing,
              ElementsAre("//dcfs:foo_test", "FooTest.Works"));
  EXPECT_EQ(report.at_last.outcome, Outcome::kPassed);
  // Left as found: the starting branch is checked out again.
  EXPECT_THAT(runner.Checkouts(),
              ElementsAre(std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kParentSha,
                          std::string("git checkout -q --detach ") + kFirstSha,
                          std::string("git checkout -q --detach ") + kLastSha,
                          "git checkout -q step-x"));
}

TEST(CheckTest, RunsBazelWithTheCallersFlags) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST",
                                      .last = "LAST",
                                      .bazel_flags = {"--config=fast"}}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls,
              Contains("bazel test --keep_going "
                       "--test_output=errors --color=no --curses=no "
                       "--config=fast //dcfs:foo_test"));
}

TEST(CheckTest, RejectsTestsThatPassAtTheFirstCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kPassed);
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("passed at the first commit")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, RejectsTestsThatStillFailAtTheLastCommit) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kLastSha] =
      Exit(3, "[  FAILED  ] FooTest.Works (0 ms)\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.at_last.outcome, Outcome::kTestsFailed);
  EXPECT_THAT(report.at_last.failing, ElementsAre("FooTest.Works"));
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("fail at the last")));
}

TEST(CheckTest, ABuildFailureAtTheFirstCommitCountsAsFailingAndIsLabelled) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc: no member 'Bar'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
  EXPECT_THAT(FormatReport(report), HasSubstr("build failed"));
}

TEST(CheckTest, RejectsAFirstCommitThatTouchesCode) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0,
                                   "A\tdcfs/foo_test.cc\n"
                                   "M\tdcfs/foo.cc\n"
                                   "D\tdocs/old.md\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("dcfs/foo.cc"), HasSubstr("docs/old.md")));
  // Nothing was built or checked out.
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

TEST(CheckTest, RejectsAFirstCommitWithNoFiles) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("touches no file")));
}

TEST(CheckTest, RejectsTestFilesNoTestTargetOwns) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, TestFilesAtTheRepositoryRootAreInPackageRoot) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "A\tx_test.py\n");
  runner.answers[std::string("git cat-file -e ") + kFirstSha + ":BUILD.bazel"] =
      Exit(0, "");
  runner.answers[QueryLine("tests(//...) ^ rdeps(//..., set(//:x_test.py))")] =
      Exit(0, "//:x_test\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//:x_test"));
}

TEST(CheckTest, RefusesADirtyTreeBeforeTouchingGit) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git status --porcelain"] = Exit(0, " M dcfs/foo.cc\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("uncommitted")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, RefusesAFirstCommitThatIsNotAnAncestorOfTheLast) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git merge-base --is-ancestor ") + kFirstSha +
                 " " + kLastSha] = Exit(1, "");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("ancestor")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckTest, RestoresTheStartingCommitWhenDetached) {
  ScriptedRunner runner = HappyRunner();
  runner.head = "3333";
  runner.answers["git rev-parse --abbrev-ref HEAD"] = Exit(0, "HEAD\n");
  runner.answers["git rev-parse HEAD"] = Exit(0, "3333\n");
  ASSERT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}), IsOk());
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q 3333");
}

TEST(CheckTest, RestoresTheStartingBranchWhenBazelItselfBreaks) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 2")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

std::string DiffTree() {
  return absl::StrCat(
      "git diff-tree --no-commit-id --name-status -r --no-renames --root ",
      kFirstSha);
}

TEST(CheckTest, AQueryThatCannotLoadAPackageAtTheFirstCommitIsABuildFailure) {
  // At the first commit the test's rule does not load (it needs a library the
  // code commit adds): the query is partial, and the target is found at the
  // last commit.
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(3, "ERROR: dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kSourceQuery))] =
      Exit(3, "ERROR: dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: dcfs/foo_test.cc:3:1: no such target '//dcfs:foo'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test"));
  EXPECT_EQ(report.at_first.outcome, Outcome::kBuildFailed);
}

TEST(CheckTest, AQueryThatCannotLoadAPackageTheSliceDoesNotTouchIsNoVerdict) {
  // //other does not load, and the slice touches only //dcfs: the answer from
  // the packages that did load says nothing about the slice.
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(3, "ERROR: error loading package 'other'\n//dcfs:foo_test\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, AFailingPackageIsNotATouchedOneByItsPrefix) {
  // dcfs_extra shares a prefix with the touched dcfs, a/dcfs a last directory,
  // and /elsewhere/dcfs is outside the workspace; none of them is it.
  for (const char *failing :
       {"ERROR: /ws/dcfs_extra/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: /ws/a/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: /elsewhere/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n",
        "ERROR: error loading package 'a/dcfs'\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
    runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
        Exit(3, failing);
    EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")))
        << failing;
  }
}

TEST(CheckTest, AWorkspaceThatCannotBeFoundLeavesTheQueryNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["bazel info workspace"] = Exit(1, "no workspace");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(3, "ERROR: /ws/dcfs/BUILD.bazel:1:1: no such target '//x:y'\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("workspace")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, AQueryThatExitsThreeNamingNoPackageIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(3, "ERROR: something else went wrong\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
}

TEST(CheckTest, AQueryThatCannotLoadATouchedPackageNamedByItsPathIsPartial) {
  // Bazel names a BUILD file by its absolute path, and a package the slice
  // touches by name; the targets are found at the last commit.
  for (const char *failing :
       {"ERROR: /ws/dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n",
        "ERROR: error loading package 'dcfs': Unable to load package\n",
        "ERROR: no such package 'dcfs': BUILD file not found\n"}) {
    ScriptedRunner runner = HappyRunner();
    runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
    runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
        Exit(3, failing);
    runner
        .query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kSourceQuery))] =
        Exit(3, failing);
    ASSERT_OK_AND_ASSIGN(Report report,
                         Check(runner, {.first = "FIRST", .last = "LAST"}));
    EXPECT_THAT(report.targets, ElementsAre("//dcfs:foo_test")) << failing;
  }
}

TEST(CheckTest, AnUnterminatedPackageNameIsNoVerdict) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", QueryLine(kQuery))] =
      Exit(3, "ERROR: error loading package 'dcfs\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
}

TEST(CheckTest, ARootBuildFileNamedByItsPathIsThePackageRoot) {
  // The slice touches the root package, which an absolute path names as the
  // workspace itself.
  ScriptedRunner runner = HappyRunner();
  runner.answers[std::string("git diff-tree --no-commit-id --name-status -r "
                             "--no-renames --root ") +
                 kFirstSha] = Exit(0, "A\tx_test.py\n");
  runner.answers[std::string("git cat-file -e ") + kFirstSha + ":BUILD.bazel"] =
      Exit(0, "");
  runner.answers["bazel info workspace"] = Exit(0, "/ws\n");
  const std::string root_query =
      QueryLine("tests(//...) ^ rdeps(//..., set(//:x_test.py))");
  runner.answers[root_query] = Exit(0, "//:x_test\n");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", root_query)] =
      Exit(3, "ERROR: /ws/BUILD.bazel:1:1: no such target '//:lib'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//:x_test"));
}

TEST(CheckTest, ATargetThatPassesWhileAnotherFailsIsReportedNotRejected) {
  // //dcfs:data_test only reads the changed test data; its own sources did not
  // change, so it may pass at the first commit.
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:data_test\n");
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:data_test                  PASSED in 1s\n"
           "//dcfs:foo_test                   FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(report.at_first.passed, ElementsAre("//dcfs:data_test"));
  EXPECT_THAT(FormatReport(report),
              HasSubstr("passed at first: //dcfs:data_test"));
}

TEST(CheckTest, RejectsATargetWhoseOwnSourceChangedAndStillPasses) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] =
      Exit(0, "//dcfs:foo_test\n//dcfs:data_test\n");
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_test                   PASSED in 1s\n"
           "//dcfs:data_test                  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_test passed at the first "
                                    "commit")));
}

TEST(CheckTest, ABuildFailureNamingNeitherATestFileNorATargetIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1, "ERROR: unrelated/BUILD:3: boom\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
}

TEST(CheckTest, TheReportQuotesTheBuildErrorsForTheReviewerToConfirm) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: dcfs/foo_test.cc:3:1: no member named 'Bar'\n"
           "ERROR: dcfs/foo_test.cc:4:1: no member named 'Baz'\n"
           "ERROR: a\nERROR: b\nERROR: c\nERROR: d\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.at_first.errors, SizeIs(5));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("error: ERROR: dcfs/foo_test.cc:3:1"));
  EXPECT_THAT(text, HasSubstr("confirm the error names a symbol or target "
                              "the code commit adds"));
}

TEST(ParsePassedTest, ReadsPassedAndCachedTargets) {
  EXPECT_THAT(ParsePassed("//a:t   PASSED in 1s\n"
                          "//b:u   FAILED in 2s\n"
                          "//c:v   (cached) PASSED in 0.1s\n"),
              ElementsAre("//a:t", "//c:v"));
}

TEST(CheckErrorsTest, GitStatusFailing) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git status --porcelain"] = Exit(128, "not a repository");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
}

TEST(CheckErrorsTest, UnknownRevision) {
  ScriptedRunner runner = HappyRunner();
  runner.answers["git rev-parse --verify LAST^{commit}"] = Exit(128, "bad");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 128")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

TEST(CheckErrorsTest, UnreadableDiffTree) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "garbage\n");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("unreadable line")));
}

TEST(CheckErrorsTest, TestFileInNoBazelPackage) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha,
                              ":dcfs/BUILD.bazel")] = Exit(128, "");
  runner.answers[absl::StrCat("git cat-file -e ", kFirstSha, ":BUILD.bazel")] =
      Exit(128, "");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no Bazel package")));
}

TEST(CheckErrorsTest, QueryThatFailsOutright) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[QueryLine(kQuery)] = Exit(7, "server died");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 7")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckErrorsTest, CheckoutOfTheFirstCommitFailsAndTheBranchIsRestored) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert(
      absl::StrCat("git checkout -q --detach ", kFirstSha));
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckErrorsTest, RestoringTheBranchFailsAfterASuccessfulCheck) {
  ScriptedRunner runner = HappyRunner();
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(
      Check(runner, {.first = "FIRST", .last = "LAST"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("cannot checkout")));
}

TEST(CheckErrorsTest, RestoringFailsAfterBazelBroke) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(2, "FATAL: bazel crashed\n");
  runner.failing_checkouts.insert("git checkout -q step-x");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("exit 2"),
                             HasSubstr("restoring step-x failed"))));
}

// One rule as `bazel query --output=build` prints it.
std::string BuildRule(std::string_view kind, std::string_view name,
                      std::string_view extra = "", int line = 10) {
  return absl::StrCat("# /w/dcfs/BUILD.bazel:", line, ":1\n", kind, "(\n",
                      "  name = \"", name, "\",\n", extra, ")\n", "# Rule ",
                      name, " instantiated at (most recent call):\n",
                      "#   /w/dcfs/BUILD.bazel:", line, ":1 in <toplevel>\n");
}

TEST(BuildRuleViolationsTest, NewTestsAndTheirTestonlyPartsAreAllowed) {
  const std::string after = absl::StrCat(
      BuildRule("sh_test", "foo_test"),
      BuildRule("cc_binary", "foo_test_bin", "  testonly = True,\n"),
      "# /w/dcfs/BUILD.bazel:30:1\ngenrule(\n  name = \"foo_test_cpio\",\n"
      "  generator_name = \"foo_test\",\n)\n");
  EXPECT_THAT(BuildRuleViolations("", after), IsEmpty());
}

TEST(BuildRuleViolationsTest, AChangedTestSuiteIsAllowed) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("test_suite", "every_test", "  tests = [],\n"),
                  BuildRule("test_suite", "every_test",
                            "  tests = [\":foo_test\"],\n")),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, ANewLibraryThatIsNotTestonlyIsRefused) {
  EXPECT_THAT(BuildRuleViolations("", BuildRule("cc_library", "helper")),
              ElementsAre(HasSubstr("helper")));
}

TEST(BuildRuleViolationsTest, ANewTestonlyLibraryIsAllowed) {
  EXPECT_THAT(BuildRuleViolations(
                  "", BuildRule("cc_library", "helper", "  testonly = 1,\n")),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, ChangingAProductionRuleIsRefused) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("cc_library", "lib", "  deps = [],\n"),
                  BuildRule("cc_library", "lib", "  deps = [\"x\"],\n")),
              ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, ChangingVisibilityIsRefusedEvenOnATestRule) {
  EXPECT_THAT(
      BuildRuleViolations(
          BuildRule("sh_test", "t", "  visibility = [\"//a:__pkg__\"],\n"),
          BuildRule("sh_test", "t", "  visibility = [\"//b:__pkg__\"],\n")),
      ElementsAre(HasSubstr("visibility")));
}

TEST(BuildRuleViolationsTest, AddingASourceToATestIsAllowed) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("sh_test", "t", "  srcs = [\"a\"],\n"),
                  BuildRule("sh_test", "t", "  srcs = [\"a\", \"b\"],\n")),
              IsEmpty());
}

// A srcs list, as `bazel query --output=build` prints it: on one line.
std::string Srcs(std::initializer_list<std::string_view> labels) {
  std::vector<std::string> quoted;
  for (std::string_view label : labels) {
    quoted.push_back(absl::StrCat("\"", label, "\""));
  }
  return absl::StrCat("  srcs = [", absl::StrJoin(quoted, ", "), "],\n");
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAnyRulesSrcsIsAllowed) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("filegroup", "sources", Srcs({"//dcfs:a.cc"})),
                  BuildRule("filegroup", "sources",
                            Srcs({"//dcfs:a.cc", "//dcfs:b_test.cc"}))),
              IsEmpty());
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("filegroup", "sources",
                            Srcs({"//dcfs:a.cc", "//dcfs:b_test.cc"})),
                  BuildRule("filegroup", "sources", Srcs({"//dcfs:a.cc"}))),
              IsEmpty());
}

// A real query prints a glob's labels on one line.
TEST(BuildRuleViolationsTest, TestFilesInAnInlineSrcsListAreAllowed) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("filegroup", "sources",
                            "  srcs = [\"//dcfs:a.cc\", \"//dcfs:a.h\"],\n"),
                  BuildRule("filegroup", "sources",
                            "  srcs = [\"//dcfs:a.cc\", \"//dcfs:a.h\", "
                            "\"//dcfs:b_test.cc\"],\n")),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, ACodeFileInAnInlineSrcsListIsRefused) {
  EXPECT_THAT(
      BuildRuleViolations(
          BuildRule("filegroup", "sources", "  srcs = [\"//dcfs:a.cc\"],\n"),
          BuildRule("filegroup", "sources",
                    "  srcs = [\"//dcfs:a.cc\", \"//dcfs:b.cc\"],\n")),
      ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, ACodeFileAddedToAProductionRulesSrcsIsRefused) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("filegroup", "sources", Srcs({"//dcfs:a.cc"})),
                  BuildRule("filegroup", "sources",
                            Srcs({"//dcfs:a.cc", "//dcfs:b.cc"}))),
              ElementsAre(HasSubstr("sources")));
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("filegroup", "sources", Srcs({"//dcfs:a.cc"})),
                  BuildRule("filegroup", "sources",
                            Srcs({"//dcfs:a.cc", "//dcfs:b_test.cc"}) +
                                "  visibility = [\"//x:__pkg__\"],\n")),
              ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, WideningVisibilityToATestonlyPackageIsRefused) {
  EXPECT_THAT(
      BuildRuleViolations(BuildRule("filegroup", "sources",
                                    "  visibility = [\"//tools:__pkg__\"],\n"),
                          BuildRule("filegroup", "sources",
                                    "  visibility = [\"//tools:__pkg__\", "
                                    "\"//dcfs/testonly:__pkg__\"],\n")),
      ElementsAre(HasSubstr("changes visibility")));
}

TEST(BuildRuleViolationsTest, ATestonlyDepAddedToAProductionRuleIsRefused) {
  EXPECT_THAT(
      BuildRuleViolations(BuildRule("filegroup", "sources", "  deps = [],\n"),
                          BuildRule("filegroup", "sources",
                                    "  deps = [\"//dcfs/testonly:x\"],\n")),
      ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, AKindChangeWithATestSrcIsRefused) {
  EXPECT_THAT(
      BuildRuleViolations(BuildRule("cc_library", "lib", Srcs({"//dcfs:a.cc"})),
                          BuildRule("cc_binary", "lib",
                                    Srcs({"//dcfs:a.cc", "//dcfs:b_test.cc"}))),
      ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, ACodeFileSwappedForATestFileIsRefused) {
  EXPECT_THAT(
      BuildRuleViolations(
          BuildRule("filegroup", "sources", Srcs({"//dcfs:a.cc"})),
          BuildRule("filegroup", "sources", Srcs({"//dcfs:a_test.cc"}))),
      ElementsAre(HasSubstr("sources")));
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAnEmptySrcsIsAllowed) {
  EXPECT_THAT(
      BuildRuleViolations(
          BuildRule("filegroup", "sources", "  srcs = [],\n"),
          BuildRule("filegroup", "sources", Srcs({"//dcfs:a_test.cc"}))),
      IsEmpty());
}

TEST(BuildRuleViolationsTest, ATestFileAddedToAProductionLibraryIsRefused) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("cc_library", "lib", Srcs({"//dcfs:a.cc"})),
                  BuildRule("cc_library", "lib",
                            Srcs({"//dcfs:a.cc", "//dcfs/testonly:x.cc"}))),
              ElementsAre(HasSubstr("lib")));
}

TEST(BuildRuleViolationsTest, MovedRulesAreNotChangedRules) {
  EXPECT_THAT(BuildRuleViolations(BuildRule("cc_library", "lib", "", 10),
                                  BuildRule("cc_library", "lib", "", 25)),
              IsEmpty());
}

TEST(BuildRuleViolationsTest, RemovingAProductionRuleIsRefused) {
  EXPECT_THAT(BuildRuleViolations(BuildRule("cc_library", "lib"), ""),
              ElementsAre(HasSubstr("lib")));
}

TEST(CheckTest, RejectsABuildFileThatAddsAProductionLibrary) {
  ScriptedRunner runner = HappyRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", BuildQueryLine("dcfs"))] =
      Exit(0, BuildRule("cc_library", "helper"));
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("//dcfs:helper")));
  EXPECT_EQ(runner.Checkouts().back(), "git checkout -q step-x");
}

TEST(CheckTest, ABuildFileNewAtTheFirstCommitHasNothingToCompareWith) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[absl::StrCat("git cat-file -e ", kParentSha,
                              ":dcfs/BUILD.bazel")] = Exit(128, "");
  runner.query_at_head[absl::StrCat(kFirstSha, "|", BuildQueryLine("dcfs"))] =
      Exit(0, BuildRule("sh_test", "foo_test"));
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
}

// A real `bazel query --output=build` of a library with a multi-element
// visibility, a macro's test binary and its generated rule.
std::string RealBuildQuery() {
  absl::StatusOr<std::string> text =
      testonly::ReadFileToString("/test/data/testdata/build_query.txt");
  return text.ok() ? *text : std::string();
}

TEST(RealBuildQueryTest, TheFileIsThere) {
  EXPECT_THAT(RealBuildQuery(), HasSubstr("name = \"status\""));
}

TEST(RealBuildQueryTest, ComparedWithItselfNothingChanged) {
  EXPECT_THAT(BuildRuleViolations(RealBuildQuery(), RealBuildQuery()),
              IsEmpty());
}

TEST(RealBuildQueryTest, GeneratorLocationsMoveWithTheLineNumbers) {
  const std::string moved = absl::StrReplaceAll(
      RealBuildQuery(), {{"BUILD.bazel:811:13", "BUILD.bazel:900:1"},
                         {"BUILD.bazel:196:11", "BUILD.bazel:20:1"}});
  ASSERT_NE(moved, RealBuildQuery());
  EXPECT_THAT(BuildRuleViolations(RealBuildQuery(), moved), IsEmpty());
}

TEST(RealBuildQueryTest, OnlyTheProductionLibraryIsAViolation) {
  EXPECT_THAT(BuildRuleViolations("", RealBuildQuery(), "dcfs"),
              ElementsAre(HasSubstr("//dcfs:status")));
}

TEST(RealBuildQueryTest, ATestBinaryGainingOrChangingVisibilityIsRefused) {
  const std::string with_visibility = absl::StrReplaceAll(
      RealBuildQuery(), {{"testonly = True,\n  features",
                          "testonly = True,\n  visibility = [\"//a:__pkg__\", "
                          "\"//b:__pkg__\"],\n  features"}});
  const std::string changed = absl::StrReplaceAll(
      with_visibility, {{"\"//b:__pkg__\"", "\"//c:__pkg__\""}});
  EXPECT_THAT(BuildRuleViolations(with_visibility, changed),
              ElementsAre(HasSubstr("test_first_test_bin changes visibility")));
}

TEST(BuildRuleViolationsTest, AVisibilityListOverSeveralLinesIsReadToItsEnd) {
  const std::string before = BuildRule(
      "sh_test", "t",
      "  visibility = [\n    \"//a:__pkg__\",\n    \"//b:__pkg__\",\n  ],\n");
  const std::string after = BuildRule(
      "sh_test", "t",
      "  visibility = [\n    \"//a:__pkg__\",\n    \"//c:__pkg__\",\n  ],\n");
  EXPECT_THAT(BuildRuleViolations(before, after),
              ElementsAre(HasSubstr("t changes visibility")));
}

TEST(BuildRuleViolationsTest, ARuleBecomingTestonlyWasProductionBefore) {
  EXPECT_THAT(BuildRuleViolations(
                  BuildRule("cc_library", "lib"),
                  BuildRule("cc_library", "lib", "  testonly = True,\n")),
              ElementsAre(HasSubstr("lib")));
}

TEST(CheckTest, RejectsACommitThatOnlyChangesABuildFile) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("changes no test file")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
  EXPECT_THAT(runner.calls, Not(Contains(StartsWith("bazel"))));
}

TEST(CheckTest, ADeletedTestFileIsNotQueried) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] =
      Exit(0, "A\tdcfs/foo_test.cc\nD\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  for (const std::string &call : runner.calls) {
    EXPECT_THAT(call, Not(HasSubstr("old_test.cc")));
  }
}

TEST(CheckTest, ACommitThatOnlyDeletesTestsIsRejected) {
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "D\tdcfs/old_test.cc\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("changes no test file")));
  EXPECT_THAT(runner.Checkouts(), IsEmpty());
}

// The last checkout, or empty when there was none (the tests below must fail
// rather than crash on code that never got that far).
std::string LastCheckout(const ScriptedRunner &runner) {
  const std::vector<std::string> checkouts = runner.Checkouts();
  return checkouts.empty() ? "" : checkouts.back();
}

TEST(CheckTest, OwnersAreFoundWithTestsWhichCoversAnyTestRule) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted());
  EXPECT_THAT(runner.calls, Contains(QueryLine(kQuery)));
  for (const std::string &call : runner.calls) {
    EXPECT_THAT(call, Not(HasSubstr("kind(")));
  }
}

TEST(CheckTest, ATestSuiteExpandedByTestsDoesNotMakeItsOtherMembersOwners) {
  // //dcfs:suite holds reader_test, which reads the changed data, and
  // other_test, which does not: `tests(rdeps(...))` lists both, and a slice of
  // data only would be accepted on other_test failing.
  ScriptedRunner runner = HappyRunner();
  runner.answers[DiffTree()] = Exit(0, "A\tdcfs/testdata/case.txt\n");
  runner.answers[QueryLine(
      "tests(//...) ^ rdeps(//..., set(//dcfs:testdata/case.txt))")] =
      Exit(0, "//dcfs:reader_test\n");
  runner.answers[QueryLine(
      "tests(rdeps(//..., set(//dcfs:testdata/case.txt)))")] =
      Exit(0, "//dcfs:reader_test\n//dcfs:other_test\n");
  runner.test_lines[absl::StrCat(
      "bazel test --keep_going --test_output=errors --color=no --curses=no ",
      "//dcfs:reader_test //dcfs:other_test")] =
      Exit(3,
           "//dcfs:other_test              FAILED in 1s\n"
           "//dcfs:reader_test             PASSED in 1s\n");
  runner.test_results[kFirstSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  runner.test_results[kLastSha] =
      Exit(0, "//dcfs:reader_test             PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_THAT(report.targets, ElementsAre("//dcfs:reader_test"));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, Contains(HasSubstr("every test passed")));
}

TEST(CheckTest, ABuildErrorNamingAnotherTargetWithTheSamePrefixIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: no such target '//dcfs:foo_test_extra'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
  // The target itself, quoted or at the end of a sentence, is named.
  for (const char *error : {"ERROR: no such target '//dcfs:foo_test'\n",
                            "ERROR: could not build //dcfs:foo_test.\n"}) {
    ScriptedRunner named = HappyRunner();
    named.test_results[kFirstSha] = Exit(1, error);
    ASSERT_OK_AND_ASSIGN(Report found,
                         Check(named, {.first = "FIRST", .last = "LAST"}));
    EXPECT_TRUE(found.Accepted()) << error;
  }
}

TEST(CheckTest, ABuildErrorNamingAnotherFileWithTheSameNameInsideIsRefused) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(1,
                                        "ERROR: dcfs/foo_test.cc.orig:3:1: x\n"
                                        "ERROR: olddcfs/foo_test.cc:3:1: y\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("name no test file or target")));
}

std::string RbuildfilesLine(std::string_view paths) {
  return absl::StrCat(
      "bazel query --keep_going --universe_scope=//... --output=label "
      "--color=no --curses=no rbuildfiles(",
      paths, ")");
}

// The rules of dcfs/BUILD.bazel at the parent and at the first commit.
void ScriptDcfsRules(ScriptedRunner &runner, std::string parent,
                     std::string first) {
  runner.query_at_head[absl::StrCat(kParentSha, "|", BuildQueryLine("dcfs"))] =
      Exit(0, std::move(parent));
  runner.query_at_head[absl::StrCat(kFirstSha, "|", BuildQueryLine("dcfs"))] =
      Exit(0, std::move(first));
}

// The `@@` line of a hunk of `git diff -U0` that adds `count` lines from line
// `first` of the new file.
std::string Hunk(int first, int count) {
  return absl::StrCat(
      "@@ -", first - 1, ",0 +", first, ",", count, " @@\n",
      absl::StrJoin(std::vector<std::string>(count, "+  x"), "\n"), "\n");
}

// A hunk that adds these lines from line `first`.
std::string Hunk(int first, std::initializer_list<std::string_view> added) {
  std::string text = absl::StrCat("@@ -", first - 1, ",0 +", first, ",",
                                  added.size(), " @@\n");
  for (std::string_view line : added) absl::StrAppend(&text, "+", line, "\n");
  return text;
}

// A hunk that deletes these lines, which were below line `after` (new file).
std::string DeletedHunk(int after,
                        std::initializer_list<std::string_view> gone) {
  std::string text =
      absl::StrCat("@@ -", after + 1, ",", gone.size(), " +", after, ",0 @@\n");
  for (std::string_view line : gone) absl::StrAppend(&text, "-", line, "\n");
  return text;
}

// A call of `kind` that fills exactly `lines` lines (at least three).
std::string Call(std::string_view kind, std::string_view name, int lines) {
  std::string text = absl::StrCat(kind, "(\n    name = \"", name, "\",\n");
  for (int i = 3; i < lines; ++i) {
    absl::StrAppend(&text, "    arg", i, " = 1,\n");
  }
  return absl::StrCat(text, ")");
}

// A BUILD file whose blocks start at the given lines, with blank lines
// between them.
std::string BuildLines(
    std::initializer_list<std::pair<int, std::string>> blocks) {
  std::string text;
  int line = 1;
  for (const auto &[at, block] : blocks) {
    for (; line < at; ++line) text += "\n";
    absl::StrAppend(&text, block, "\n");
    line += 1 + static_cast<int>(absl::c_count(block, '\n'));
  }
  return text;
}

// The text of dcfs/BUILD.bazel in the first commit (`git show`), which says
// where each statement ends.
void ScriptDcfsBuildText(ScriptedRunner &runner, std::string text) {
  runner.answers[absl::StrCat("git show ", kFirstSha, ":dcfs/BUILD.bazel")] =
      Exit(0, std::move(text));
}

// What `git diff-tree -p -U0` prints for dcfs/BUILD.bazel in the first commit:
// the hunks, which say which lines of the file the commit touched.
void ScriptDcfsHunks(ScriptedRunner &runner,
                     std::initializer_list<std::string> hunks) {
  runner.answers[absl::StrCat(
      "git diff-tree -p -U0 --no-commit-id --no-renames --root ", kFirstSha,
      " -- dcfs/BUILD.bazel")] =
      Exit(0, absl::StrCat("diff --git a/dcfs/BUILD.bazel b/dcfs/BUILD.bazel\n"
                           "--- a/dcfs/BUILD.bazel\n+++ b/dcfs/BUILD.bazel\n",
                           absl::StrJoin(hunks, "")));
}

// A slice that adds the Starlark test file dcfs/foo_test.bzl and calls its
// rule in dcfs/BUILD.bazel (lines 20 to 24) as //dcfs:foo_analysis_test, below
// the package's old_test (line 10). dcfs/BUILD.bazel is the only package that
// loads the file.
ScriptedRunner BzlRunner() {
  ScriptedRunner r = HappyRunner();
  r.answers[DiffTree()] = Exit(0,
                               "A\tdcfs/foo_test.bzl\n"
                               "M\tdcfs/BUILD.bazel\n");
  r.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n");
  r.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//dcfs:old_test\n");
  ScriptDcfsRules(
      r, BuildRule("sh_test", "old_test"),
      absl::StrCat(BuildRule("sh_test", "old_test"),
                   BuildRule("foo_test", "foo_analysis_test", "", 20)));
  ScriptDcfsHunks(r, {Hunk(20, 5)});
  ScriptDcfsBuildText(
      r, BuildLines({{10, Call("sh_test", "old_test", 3)},
                     {20, Call("foo_test", "foo_analysis_test", 5)}}));
  r.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  return r;
}

TEST(CheckTest, AStarlarkTestSliceWhoseNewTestFailsFirstIsAccepted) {
  ScriptedRunner runner = BzlRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
  EXPECT_THAT(report.at_first.failing, ElementsAre("//dcfs:foo_analysis_test"));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, AStarlarkTestFileIsOwnedByTheTestsOfEveryPackageLoadingIt) {
  // rbuildfiles names the BUILD files that load it, directly or through
  // another .bzl; `rdeps` cannot, because a .bzl file is no target.
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//test/qemu:BUILD.bazel\n");
  runner.answers[QueryLine("tests(//dcfs:all + //test/qemu:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//test/qemu:q_test\n");
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//test/qemu:q_test             PASSED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//test/qemu:q_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//test/qemu:q_test"));
}

TEST(CheckTest, StarlarkAndOtherTestFilesAreOwnedTogether) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.cc\n"
                                    "A\tdcfs/foo_test.bzl\n"
                                    "A\tdcfs/bar_test.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  // The query language takes a comma-separated list: `rbuildfiles(a b)` is a
  // syntax error (exit 2). A package that loads both is named once.
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl,dcfs/bar_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//dcfs:BUILD.bazel\n");
  runner.answers[QueryLine(
      "(tests(//...) ^ rdeps(//..., set(//dcfs:foo_test.cc))) + "
      "tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_test\n//dcfs:foo_analysis_test\n");
  runner.answers[QueryLine(kSourceQuery)] = Exit(0, "//dcfs:foo_test\n");
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_test                FAILED in 1s\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  runner.test_results[kLastSha] = Exit(0, "//dcfs:foo_test PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_test", "//dcfs:foo_analysis_test"));
}

TEST(CheckTest, AnyStarlarkFileThatIsATestFileIsOwnedByItsLoaders) {
  // A .bzl under testonly/ is a test file, and no target, like a *_test.bzl.
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/testonly/helpers.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  runner.answers[RbuildfilesLine("dcfs/testonly/helpers.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
  EXPECT_THAT(report.targets,
              ElementsAre("//dcfs:foo_analysis_test", "//dcfs:old_test"));
}

TEST(CheckTest, AStarlarkFileLoadedByNoPackageHasNoOwner) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] = Exit(0, "");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons, ElementsAre(HasSubstr("no test target")));
}

TEST(CheckTest, AFailureOfALoaderTestTheSliceDoesNotAddIsNotCredited) {
  // old_test is in a package that loads the file, but no statement of the
  // slice adds or changes it.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AStarlarkTestThatPassesAtTheFirstCommitIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(0,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestOfAPackageWhoseBuildFileDidNotChangeIsNotCredited) {
  // //test/qemu:foo_analysis_test has the name of a statement the slice adds,
  // in a package whose BUILD file the slice does not touch.
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
      Exit(0, "//dcfs:BUILD.bazel\n//test/qemu:BUILD.bazel\n");
  runner.answers[QueryLine("tests(//dcfs:all + //test/qemu:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//test/qemu:foo_analysis_test\n");
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//test/qemu:foo_analysis_test  FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATestWhoseNameOnlyBoundsAChangedStatementsNameIsNotCredited) {
  // `foo` is a prefix of the added `foo_bar` and a suffix of the added
  // `bar_foo`; it is neither.
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo\n//dcfs:foo_bar\n//dcfs:bar_foo\n");
  ScriptDcfsRules(runner, BuildRule("sh_test", "foo"),
                  absl::StrCat(BuildRule("sh_test", "foo", "", 10),
                               BuildRule("foo_test", "foo_bar", "", 20),
                               BuildRule("foo_test", "bar_foo", "", 30)));
  ScriptDcfsHunks(runner, {Hunk(20, 15)});
  ScriptDcfsBuildText(runner,
                      BuildLines({{10, Call("sh_test", "foo", 5)},
                                  {20, Call("foo_test", "foo_bar", 5)},
                                  {30, Call("foo_test", "bar_foo", 5)}}));
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo                     FAILED in 1s\n"
           "//dcfs:foo_bar                 PASSED in 1s\n"
           "//dcfs:bar_foo                 PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AllTheRulesOfAChangedStatementAreAddedByIt) {
  // The statement at line 10 makes x (a testonly binary) and x_inner, a test
  // whose own text does not change when the statement's arguments do.
  const std::string generated = "  generator_name = \"x\",\n";
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] = Exit(0, "//dcfs:x_inner\n");
  ScriptDcfsRules(
      runner,
      absl::StrCat(BuildRule("sh_binary", "x", generated + "  testonly = 1,\n"),
                   BuildRule("sh_test", "x_inner", generated)),
      absl::StrCat(
          BuildRule("sh_binary", "x",
                    generated + "  testonly = 1,\n  args = [\"a\"],\n"),
          BuildRule("sh_test", "x_inner", generated)));
  ScriptDcfsHunks(runner, {Hunk(12, 1)});
  ScriptDcfsBuildText(runner, BuildLines({{10, Call("x", "x", 5)}}));
  runner.test_results[kFirstSha] =
      Exit(3, "//dcfs:x_inner                 FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ABuildFileThatCannotBeReadAtTheFirstCommitIsNoVerdict) {
  // The package does not load (the test file needs what the code adds): the
  // rules of its BUILD file are unknown, so there is nothing to credit.
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|", BuildQueryLine("dcfs"))] =
      Exit(3, "ERROR: error loading package 'dcfs'\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, AnRbuildfilesThatDoesNotLoadEverythingIsNoVerdict) {
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    RbuildfilesLine("dcfs/foo_test.bzl"))] =
      Exit(3, "ERROR: error loading package 'dcfs'\n//dcfs:BUILD.bazel\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ATestsQueryThatDoesNotLoadEverythingIsNoVerdictForStarlark) {
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    QueryLine("tests(//dcfs:all)"))] =
      Exit(3, "ERROR: error loading package 'dcfs'\n//dcfs:old_test\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest,
     AStarlarkQueryNamingAnAbsolutePathIsNoVerdictWithoutAskingBazel) {
  // A Starlark slice tolerates no package, so the workspace is not looked up.
  ScriptedRunner runner = BzlRunner();
  runner.query_at_head[absl::StrCat(kFirstSha, "|",
                                    QueryLine("tests(//dcfs:all)"))] =
      Exit(3, "ERROR: /ws/dcfs/BUILD.bazel:9:1: no such target '//dcfs:foo'\n");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 3")));
  EXPECT_THAT(runner.calls, Not(Contains("bazel info workspace")));
}

TEST(CheckErrorsTest, RbuildfilesThatFailsOutright) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] = Exit(7, "server died");
  EXPECT_THAT(Check(runner, {.first = "FIRST", .last = "LAST"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("exit 7")));
  EXPECT_EQ(LastCheckout(runner), "git checkout -q step-x");
}

TEST(CheckTest, ATestThatOnlyMovedWithTheLinesAboveItIsNotCredited) {
  // The rule's location is a comment in the query's output and shifts with
  // every line added above it; the rule is the same.
  ScriptedRunner runner = BzlRunner();
  ScriptDcfsRules(
      runner, BuildRule("sh_test", "old_test", "", 10),
      absl::StrCat(BuildRule("foo_test", "foo_analysis_test", "", 10),
                   BuildRule("sh_test", "old_test", "", 20)));
  ScriptDcfsHunks(runner, {Hunk(10, 5)});
  ScriptDcfsBuildText(
      runner, BuildLines({{10, Call("foo_test", "foo_analysis_test", 5)},
                          {20, Call("sh_test", "old_test", 5)}}));
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       PASSED in 1s\n"
           "//dcfs:old_test                FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AMacroFileEditThatChangesARulesTextDoesNotCreditIt) {
  // The slice adds unrelated_test (line 30) to the BUILD file and edits a .bzl
  // that old_test (line 10) is made by: old_test's text changed, its statement
  // did not.
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:old_test\n//dcfs:unrelated_test\n");
  ScriptDcfsRules(
      runner, BuildRule("sh_test", "old_test", "  args = [],\n", 10),
      absl::StrCat(BuildRule("sh_test", "old_test", "  args = [\"x\"],\n", 10),
                   BuildRule("sh_test", "unrelated_test", "", 30)));
  ScriptDcfsHunks(runner, {Hunk(30, 5)});
  ScriptDcfsBuildText(runner,
                      BuildLines({{10, Call("sh_test", "old_test", 5)},
                                  {30, Call("sh_test", "unrelated_test", 5)}}));
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:old_test                FAILED in 1s\n"
           "//dcfs:unrelated_test          PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ATouchedTestThatPassesWhileAnotherTouchedTestFailsIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[QueryLine("tests(//dcfs:all)")] =
      Exit(0, "//dcfs:foo_analysis_test\n//dcfs:foo_b_test\n");
  ScriptDcfsRules(
      runner, BuildRule("sh_test", "old_test", "", 10),
      absl::StrCat(BuildRule("sh_test", "old_test", "", 10),
                   BuildRule("foo_test", "foo_analysis_test", "", 20),
                   BuildRule("foo_test", "foo_b_test", "", 30)));
  ScriptDcfsHunks(runner, {Hunk(20, 15)});
  ScriptDcfsBuildText(
      runner, BuildLines({{10, Call("sh_test", "old_test", 3)},
                          {20, Call("foo_test", "foo_analysis_test", 5)},
                          {30, Call("foo_test", "foo_b_test", 5)}}));
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       FAILED in 1s\n"
           "//dcfs:foo_b_test              PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("//dcfs:foo_b_test passed at the first")));
}

TEST(CheckTest, ATimeoutDoesNotCreditATest) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(3,
           "//dcfs:foo_analysis_test       TIMEOUT in 60.0s\n"
           "//dcfs:old_test                PASSED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, AFailureToBuildDoesNotCreditATest) {
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: /w/dcfs/BUILD.bazel:20:1: Analysis of target "
           "'//dcfs:foo_analysis_test' failed\n"
           "//dcfs:foo_analysis_test       FAILED TO BUILD\n"
           "//dcfs:old_test                NO STATUS\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails at the first")));
}

TEST(CheckTest, ADeletedStarlarkTestFileIsRefused) {
  ScriptedRunner runner = BzlRunner();
  runner.answers[DiffTree()] = Exit(0,
                                    "A\tdcfs/foo_test.bzl\n"
                                    "D\tdcfs/old_test.bzl\n"
                                    "M\tdcfs/BUILD.bazel\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              ElementsAre(HasSubstr("deleting a Starlark test file is no "
                                    "tests-first slice")));
}

TEST(CheckTest, ABuildErrorNamingAnUnrelatedLoaderTestIsRefused) {
  // old_test is in a package that loads the file, but it is not a test of the
  // slice.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1, "ERROR: no such target '//dcfs:old_test'\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
}

TEST(CheckTest, ABuildErrorNamingALongerTargetOfTheSliceIsRefused) {
  // The tests fail with a `FAILED in` line, so only the build error is at
  // issue: `//dcfs:foo_analysis_test/sub` is a longer target name. And
  // `x/dcfs/foo_test.bzl` ends with the changed file's path, which is how an
  // absolute path names it.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] =
      Exit(1,
           "ERROR: no such target '//dcfs:foo_analysis_test/sub'\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("name no test file or target")));
  ScriptedRunner suffix = BzlRunner();
  suffix.test_results[kFirstSha] =
      Exit(1,
           "ERROR: x/dcfs/foo_test.bzl:3:1: boom\n"
           "//dcfs:foo_analysis_test       FAILED in 1s\n");
  ASSERT_OK_AND_ASSIGN(Report found,
                       Check(suffix, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(found.Accepted()) << FormatReport(found);
}

TEST(CheckTest, AnUnexpectedLabelFromRbuildfilesIsNoVerdict) {
  for (const char *label : {"@other//pkg:BUILD.bazel", "//dcfs:BUILD",
                            "//dcfs:foo.bzl", "//dcfs"}) {
    ScriptedRunner runner = BzlRunner();
    runner.answers[RbuildfilesLine("dcfs/foo_test.bzl")] =
        Exit(0, absl::StrCat(label, "\n"));
    EXPECT_THAT(
        Check(runner, {.first = "FIRST", .last = "LAST"}),
        StatusIs(absl::StatusCode::kInternal, HasSubstr("unexpected label")))
        << label;
  }
}

// ---- A statement ends where the BUILD text says -------------------------
//
// The statement at lines 10 to 14 makes old_gen, a test whose text changes
// through a .bzl edit (the slice edits none of its lines) and which fails at
// the first commit; the slice's hunks lie elsewhere.
ScriptedRunner GenRunner() {
  ScriptedRunner r = BzlRunner();
  r.answers[QueryLine("tests(//dcfs:all)")] = Exit(0, "//dcfs:old_gen\n");
  ScriptDcfsRules(r, BuildRule("sh_test", "old_gen", "  args = [],\n", 10),
                  BuildRule("sh_test", "old_gen", "  args = [\"x\"],\n", 10));
  ScriptDcfsBuildText(r, BuildLines({{10, Call("old_gen", "old_gen", 5)}}));
  r.test_results[kFirstSha] =
      Exit(3, "//dcfs:old_gen                 FAILED in 1s\n");
  r.test_results[kLastSha] =
      Exit(0, "//dcfs:old_gen                 PASSED in 1s\n");
  return r;
}

void ExpectNothingIsAdded(ScriptedRunner &runner) {
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails")));
}

// The first commit adds a testonly binary at `line`, after the statement.
void AddBinary(ScriptedRunner &r, int line) {
  ScriptDcfsRules(
      r, BuildRule("sh_test", "old_gen", "  args = [],\n", 10),
      absl::StrCat(
          BuildRule("sh_test", "old_gen", "  args = [\"x\"],\n", 10),
          BuildRule("sh_binary", "helper", "  testonly = 1,\n", line)));
}

TEST(CheckTest, ACommentBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  AddBinary(runner, 16);
  ScriptDcfsHunks(
      runner, {Hunk(15, {"# a helper", "sh_binary(", "    name = \"helper\",",
                         "    testonly = 1,", ")"})});
  ScriptDcfsBuildText(runner,
                      BuildLines({{10, Call("old_gen", "old_gen", 5)},
                                  {15, "# a helper"},
                                  {16, Call("sh_binary", "helper", 4)}}));
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AnAssignmentBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  AddBinary(runner, 17);
  ScriptDcfsHunks(
      runner, {Hunk(15, {"EXTRA = [\"a\"]", "", "sh_binary(",
                         "    name = \"helper\",", "    testonly = 1,", ")"})});
  ScriptDcfsBuildText(runner,
                      BuildLines({{10, Call("old_gen", "old_gen", 5)},
                                  {15, "EXTRA = [\"a\"]"},
                                  {17, Call("sh_binary", "helper", 4)}}));
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ADeletionBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {DeletedHunk(14, {"EXTRA = 1"})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AnEditAfterTheLastRuleDoesNotCreditIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(16, {"EXTRA = 1"})});
  ScriptDcfsBuildText(runner, BuildLines({{10, Call("old_gen", "old_gen", 5)},
                                          {16, "EXTRA = 1"}}));
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ABlankLineBetweenRulesDoesNotCreditTheRuleAbove) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(15, {""})});
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, ACommentInsideTheStatementDoesNotCreditIt) {
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(12, {"    # a note"})});
  ScriptDcfsBuildText(runner, BuildLines({{10,
                                           "old_gen(\n    name = \"old_gen\",\n"
                                           "    # a note\n    arg3 = 1,\n)"}}));
  ExpectNothingIsAdded(runner);
}

TEST(CheckTest, AChangedLineInsideTheStatementCreditsIt) {
  // The guard of the cases above: a code line of the statement itself.
  ScriptedRunner runner = GenRunner();
  ScriptDcfsHunks(runner, {Hunk(13, {"    arg3 = 2,"})});
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_TRUE(report.Accepted()) << FormatReport(report);
}

TEST(CheckTest, ACachedFailureAndARepeatedFailureCreditATest) {
  for (const char *line :
       {"//dcfs:foo_analysis_test       (cached) FAILED in 0.2s\n",
        "//dcfs:foo_analysis_test       FAILED in 2 out of 3 in 1.0s\n"}) {
    ScriptedRunner runner = BzlRunner();
    runner.test_results[kFirstSha] = Exit(3, line);
    ASSERT_OK_AND_ASSIGN(Report report,
                         Check(runner, {.first = "FIRST", .last = "LAST"}));
    EXPECT_TRUE(report.Accepted()) << line << FormatReport(report);
  }
}

TEST(CheckTest, AFlakyTestDoesNotCreditATest) {
  // Bazel's summary for a test that failed and then passed.
  ScriptedRunner runner = BzlRunner();
  runner.test_results[kFirstSha] = Exit(
      0, "//dcfs:foo_analysis_test  FLAKY, failed in 1 out of 3 in 1.0s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  EXPECT_FALSE(report.Accepted());
  EXPECT_THAT(report.reasons,
              Contains(HasSubstr("no test the slice adds fails")));
}

TEST(FormatReportTest, QuotesTheFailingNamesForTheMergeRecord) {
  ScriptedRunner runner = HappyRunner();
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("test-first: ACCEPTED"));
  EXPECT_THAT(text, HasSubstr("targets: //dcfs:foo_test"));
  EXPECT_THAT(text, HasSubstr("at first (111111111111): tests failed"));
  EXPECT_THAT(text, HasSubstr("  failing: FooTest.Works"));
  EXPECT_THAT(text, HasSubstr("at last (222222222222): passed"));
}

TEST(FormatReportTest, NamesTheReasonsOfARejection) {
  ScriptedRunner runner = HappyRunner();
  runner.test_results[kFirstSha] = Exit(0, "//dcfs:foo_test PASSED in 9s\n");
  ASSERT_OK_AND_ASSIGN(Report report,
                       Check(runner, {.first = "FIRST", .last = "LAST"}));
  const std::string text = FormatReport(report);
  EXPECT_THAT(text, HasSubstr("test-first: REJECTED"));
  EXPECT_THAT(text, HasSubstr("passed at the first commit"));
}

}  // namespace
}  // namespace dcfs::test_first
