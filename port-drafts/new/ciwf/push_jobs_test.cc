// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/push_jobs.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kGateSource = "GATE_SOURCE";
constexpr std::string_view kToolsBuild = "TOOLS_BUILD";
constexpr std::string_view kDriverSource = "DRIVER_SOURCE";

class TreeChecksTest : public testing::Test {
 protected:
  Problems ProblemsOf(const TreeCheckRun &run) const {
    return TreeCheckProblems(ci_, run);
  }
  Problems WithBazelrc(std::string_view line) const {
    TreeCheckRun run = run_;
    absl::StrAppend(&run.bazelrc, line, "\n");
    return ProblemsOf(run);
  }

  Workflow ci_ = WorkflowOf(kCi);
  TreeCheckRun run_ = {
      .bazelrc = FileOf(kBazelrc),
      .build = FileOf(kToolsBuild),
      .labels = AfterExtraLabels(FileOf(kGateSource)),
      .left_out = DriverLeftOut(FileOf(kDriverSource)),
  };
};

TEST_F(TreeChecksTest, TheListsAreRead) {
  EXPECT_THAT(run_.labels, SizeIs(Ge(8)));
  EXPECT_THAT(run_.labels, Contains("//tools:repo_shape_test"));
  ASSERT_THAT(run_.left_out, SizeIs(2));
  for (const auto &[list, labels] : run_.left_out) {
    ASSERT_TRUE(labels.has_value()) << list;
    EXPECT_THAT(*labels, Not(IsEmpty())) << list;
  }
}

TEST_F(TreeChecksTest, PresubmitRunsEachOnAPushAndAPullRequest) {
  EXPECT_THAT(ProblemsOf(run_), IsEmpty());
}

TEST_F(TreeChecksTest, APresubmitThatRunsLessIsRejected) {
  std::string condition = FindJob(ci_, "presubmit")->condition;
  ci_ = CiEditedFrom("presubmit",
                     {condition, "github.event_name == 'schedule'"});
  EXPECT_THAT(ProblemsOf(run_),
              Contains(HasSubstr("presubmit does not run on push")));
  ci_ = CiEditedFrom("presubmit", {"--shard=${{ matrix.shard }}/3\n",
                                   "--shard=${{ matrix.shard }}/3 --tag=x\n"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("no unfiltered")));
  ci_ = CiEditedFrom("presubmit", {"shard: [0, 1, 2]", "shard: [0, 1]"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("three shards")));
  ci_ = ParseWorkflow("jobs:\n");
  EXPECT_THAT(ProblemsOf(run_), ElementsAre("no presubmit or kernels job"));
}

TEST_F(TreeChecksTest, ACheckThatPresubmitWouldNotRunIsRejected) {
  TreeCheckRun run = run_;
  run.labels.push_back("//tools:no_such_test");
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre("no rule for //tools:no_such_test"));
  run = run_;
  run.labels.push_back("//third_party/x:y");
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre("//third_party/x:y is not in //tools"));
  run = run_;
  run.build = Edited(run_.build,
                     {"name = \"totw_citations_test\",\n    size = \"small\",",
                      "name = \"totw_citations_test\",\n    size = \"large\","});
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre(HasSubstr("is not small or medium")));
  run.build = Edited(run_.build,
                     {"name = \"gpl_link_test\",\n    size = \"small\",\n",
                      "name = \"gpl_link_test\",\n    size = \"small\",\n"
                      "    tags = [\"manual\"],\n"});
  EXPECT_THAT(ProblemsOf(run), ElementsAre(HasSubstr("is tagged manual")));
  run = run_;
  run.labels.clear();
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre("no label of kAfterExtra was read"));
}

TEST_F(TreeChecksTest, ACheckThatTheDriverLeavesOutIsRejected) {
  for (const auto &[list, labels] : run_.left_out) {
    TreeCheckRun run = run_;
    run.left_out[list]->push_back(run_.labels.front());
    EXPECT_THAT(ProblemsOf(run), ElementsAre(HasSubstr(list)));
    run.left_out[list].reset();
    EXPECT_THAT(ProblemsOf(run), ElementsAre(HasSubstr("was not read")));
  }
}

TEST_F(TreeChecksTest, AFilterInBazelrcIsRejected) {
  for (std::string_view line :
       {"test --test_tag_filters=-x", "build --test_size_filters=small",
        "common --test_timeout_filters=short", "test --test_lang_filters=cc",
        "test:fast --test_tag_filters=-x"}) {
    EXPECT_THAT(WithBazelrc(line), ElementsAre(HasSubstr(line)));
  }
}

class TestSizesTest : public testing::Test {
 protected:
  std::vector<std::string> tags_ = DriverLeftOutTags(FileOf(kDriverSource));
};

TEST_F(TestSizesTest, ThePushJobsCoverEverySizeAndTag) {
  EXPECT_THAT(tags_, UnorderedElementsAre("manual", "xfstests", "clang_tidy",
                                          "llvm_static_analyzer"));
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_), IsEmpty());
}

TEST_F(TestSizesTest, AHoleIsRejected) {
  EXPECT_THAT(
      TestSizeProblems(CiEditedFrom("presubmit", {"--sizes=small,medium",
                                                  "--sizes=small"}),
                       tags_),
      ElementsAre(HasSubstr("the sizes the push jobs run")));
  EXPECT_THAT(TestSizeProblems(CiEditedFrom("clang-tidy", {"--tag=clang_tidy",
                                                           "--tag=other"}),
                               tags_),
              Contains("no job clang-tidy runs every test tagged clang_tidy"));
  tags_.push_back("slow");
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_),
              ElementsAre(HasSubstr("the driver leaves out")));
  EXPECT_THAT(DriverLeftOutTags("no query"), IsEmpty());
}

TEST(UntestedBuildTest, PresubmitsFirstShardBuildsWhatNoTestNeeds) {
  EXPECT_THAT(UntestedBuildProblems(WorkflowOf(kCi)), IsEmpty());
  for (const Edit &edit : std::to_array<Edit>({
           {"Build what no test needs (shard 0)", "Build it"},
           {"--skip_incompatible_explicit_targets ", ""},
           {"if: ${{ !cancelled() && matrix.shard == 0 }}",
            "if: ${{ matrix.shard == 0 }}"},
           {"if: ${{ !cancelled() && matrix.shard == 0 }}",
            "if: ${{ !cancelled() }}"},
       })) {
    EXPECT_THAT(UntestedBuildProblems(CiEditedFrom("presubmit", edit)),
                SizeIs(1))
        << edit.old_text;
  }
}

TEST(JudgedBaseTest, BothJobsJudgeFromTheLastRunThatPassed) {
  EXPECT_THAT(JudgedBaseProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(JudgedBaseTest, BadWorkflowsAreRejected) {
  // From the coverage job on: jobs before it have `actions: read` too.
  for (const Edit &edit : std::to_array<Edit>({
           {"steps.diffbase.outputs.base }}", "github.event.before }}"},
           {"--marker=history-judged", "--marker=diff-coverage-judged"},
           {"--fallback=05d6d33c0c14520f6ef3b83e51ce41a3d5137937 >>",
            "--fallback= >>"},
           {"      actions: read\n    steps:", "    steps:"},
           {"          name: diff-coverage-judged\n", "          name: other\n"},
           {"if: ${{ github.event_name == 'push' && steps.gate.outcome == "
            "'success' }}\n        uses: actions/upload-artifact",
            "if: ${{ always() }}\n        uses: actions/upload-artifact"},
           {"          GH_TOKEN: ${{ github.token }}\n"
            "        run: python3 -I tools/agents/bazel_gate.py bazel run "
            "//tools:last_judged",
            "        run: python3 -I tools/agents/bazel_gate.py bazel run "
            "//tools:last_judged"},
           {"//tools:last_judged", "//tools:other"},
           {"id: diffcov\n", "id: other\n"},
       })) {
    EXPECT_THAT(JudgedBaseProblems(CiEditedFrom("coverage", edit)),
                Not(IsEmpty()))
        << edit.old_text;
  }
}

TEST(JudgedBaseTest, CoverageJudgesEveryPushAndPullRequest) {
  EXPECT_THAT(EventsWithoutCoverage(WorkflowOf(kCi)), IsEmpty());
  EXPECT_THAT(EventsWithoutCoverage(CiEditedFrom(
                  "coverage", {"github.event_name != 'schedule'",
                               "github.event_name == 'push'"})),
              ElementsAre("pull_request"));
}

TEST(ReportsTest, OneReadOnlyJobMakesEveryReport) {
  EXPECT_THAT(ReportsProblems(WorkflowOf(kCi)), IsEmpty());
}

TEST(ReportsTest, ABrokenJobIsRejected) {
  struct BadReports {
    Edit edit;
    std::string_view problem;
  };
  std::string text = FileOf(kCi);
  for (const BadReports &bad : std::to_array<BadReports>({
           {{"      - asan\n", ""}, "reports does not wait for job asan"},
           {{"\n  asan:\n",
             "\n  asan:\n        run: exec bazel run //tools:ci_profile\n"},
            "job asan builds a report tool"},
           {{"\n  badges:\n", "\n  badges:\n        run: bazel info\n"},
            "job badges, which may write, runs Bazel"},
           {{"\n  reports:\n", "\n  reports:\n      contents: write\n"},
            "reports may write to the repository"},
           {{"\n  reports:\n", "\n  report:\n"}, "no job reports"},
       })) {
    EXPECT_THAT(ReportsProblems(ParseWorkflow(Edited(text, bad.edit))),
                ElementsAre(bad.problem));
  }
}

TEST(GateExecTest, EveryTestDriverStepExecsTheGate) {
  for (std::string_view variable : {kCi, kRotation, kBackfill}) {
    EXPECT_THAT(GateWithoutExec(WorkflowOf(variable)), IsEmpty()) << variable;
  }
  EXPECT_THAT(
      GateWithoutExec(CiEditedFrom(
          "presubmit",
          {"exec python3 -I tools/agents/bazel_gate.py bazel run "
           "//tools:ci_test_driver",
           "python3 -I tools/agents/bazel_gate.py bazel run "
           "//tools:ci_test_driver"})),
      ElementsAre(HasSubstr("runs the gate without exec")));
}

TEST(GuardOrderTest, TheGuardRunsAfterTheRestoresItDownloadsFor) {
  EXPECT_THAT(GuardOrderProblems(WorkflowOf(kCi)), IsEmpty());
  std::string text = FileOf(kCi);
  std::string job = text.substr(text.find("\n  presubmit:\n"));
  constexpr std::string_view kGuard = "Guard against a host Android SDK";
  std::string moved =
      WithStepAfter(job, "Restore the repository cache", kGuard);
  EXPECT_THAT(
      GuardOrderProblems(ParseWorkflow(absl::StrCat("jobs:", moved))),
      ElementsAre("the guard runs before `Restore the repository cache`"));
  EXPECT_THAT(GuardOrderProblems(CiEditedFrom("presubmit", {kGuard, "Guard"})),
              ElementsAre("no guard step in presubmit"));
  EXPECT_THAT(GuardOrderProblems(
                  CiEditedFrom("presubmit", {"ANDROID_HOME=", "OTHER="})),
              ElementsAre(HasSubstr("the guard no longer runs")));
}

TEST(DebianTreesTest, AreFetchedWholeInEveryConfiguration) {
  std::string bazelrc = FileOf(kBazelrc);
  EXPECT_THAT(PartialTrees(bazelrc), IsEmpty());
  EXPECT_THAT(PartialTrees(absl::StrReplaceAll(
                  bazelrc, {{"common --remote_download_regex=",
                             "common:remote --remote_download_regex="}})),
              Not(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
