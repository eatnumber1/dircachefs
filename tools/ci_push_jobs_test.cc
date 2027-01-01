// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The push jobs of ci.yml against what this package's sources leave to them:
// the history gate's checks of the tree and the test driver's tags.
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_workflow/push_jobs.h"
#include "tools/ci_workflow/workflow.h"
#include "tools/ci_workflow/workflow_edits.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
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
  EXPECT_THAT(run_.labels, SizeIs(Ge(7)));
  EXPECT_THAT(run_.labels, Contains("//tools:repo_shape_test"));
  ASSERT_THAT(run_.left_out, SizeIs(2));
  for (const auto &[list, labels] : run_.left_out) {
    EXPECT_THAT(labels, Optional(Not(IsEmpty()))) << list;
  }
}

TEST_F(TreeChecksTest, AListThatIsNotThereIsSaid) {
  for (const auto &[list, labels] : DriverLeftOut("no list")) {
    EXPECT_EQ(labels, std::nullopt) << list;
  }
}

TEST_F(TreeChecksTest, PresubmitRunsEachAtNightAndOnAForksPullRequest) {
  EXPECT_THAT(ProblemsOf(run_), IsEmpty());
}

TEST_F(TreeChecksTest, APresubmitThatRunsLessIsRejected) {
  constexpr std::string_view kNotOnAFork =
      "presubmit does not run on a pull_request of a fork";
  constexpr std::string_view kNotAtNight =
      "presubmit does not run on the nightly";
  std::string condition = FindJob(ci_, "presubmit")->condition;
  ci_ = CiEditedFrom(
      "presubmit",
      {.old_text = condition, .new_text = "github.event_name == 'schedule'"});
  EXPECT_THAT(ProblemsOf(run_), Each(HasSubstr(kNotOnAFork)));
  EXPECT_THAT(ProblemsOf(run_), SizeIs(2));
  ci_ = CiEditedFrom("presubmit",
                     {.old_text = condition, .new_text = "odd(github.sha)"});
  EXPECT_THAT(ProblemsOf(run_), Contains(HasSubstr(kNotOnAFork)));
  EXPECT_THAT(ProblemsOf(run_), Contains(HasSubstr(kNotAtNight)));
  ci_ = CiEditedFrom("kernels",
                     {.old_text = "github.event.schedule == '11 8 * * *'",
                      .new_text = "github.event.schedule == '17 5 * * 1'"});
  EXPECT_THAT(ProblemsOf(run_), Each(HasSubstr(kNotAtNight)));
  EXPECT_THAT(ProblemsOf(run_), SizeIs(2));
  ci_ = CiEditedFrom(
      "kernels",
      {.old_text = "(github.event_name != 'pull_request' || "
                   "github.event.pull_request.head.repo.full_name != "
                   "github.repository)",
       .new_text = "github.event_name != 'pull_request'"});
  EXPECT_THAT(ProblemsOf(run_), Each(HasSubstr(kNotOnAFork)));
  EXPECT_THAT(ProblemsOf(run_), SizeIs(2));
  ci_ = CiEditedFrom("presubmit",
                     {.old_text = "--shard=${{ matrix.shard }}/3\n",
                      .new_text = "--shard=${{ matrix.shard }}/3 --tag=x\n"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("no unfiltered")));
  ci_ = CiEditedFrom("presubmit", {.old_text = "shard: [0, 1, 2]",
                                   .new_text = "shard: [0, 1]"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("three shards")));
  ci_ = ParseWorkflow("jobs:\n");
  EXPECT_THAT(ProblemsOf(run_), ElementsAre("no presubmit or kernels job"));
  ci_ = ParseWorkflow("jobs:\n  presubmit:\n");
  EXPECT_THAT(ProblemsOf(run_), ElementsAre("no presubmit or kernels job"));
}

TEST_F(TreeChecksTest, ACheckThatPresubmitWouldNotRunIsRejected) {
  TreeCheckRun run = run_;
  run.labels.emplace_back("//tools:no_such_test");
  EXPECT_THAT(ProblemsOf(run), ElementsAre("no rule for //tools:no_such_test"));
  run = run_;
  run.labels.emplace_back("//third_party/x:y");
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre("//third_party/x:y is not in //tools"));
  run = run_;
  run.build = Edited(
      run_.build,
      {.old_text =
           "name = \"google_stubs_current_test\",\n    size = \"small\",",
       .new_text =
           "name = \"google_stubs_current_test\",\n    size = \"large\","});
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre(HasSubstr("is not small or medium")));
  run.build = Edited(
      run_.build,
      {.old_text = "name = \"test_scope_test\",\n    size = \"small\",\n",
       .new_text = "name = \"test_scope_test\",\n    size = \"small\",\n"
                   "    tags = [\"manual\"],\n"});
  EXPECT_THAT(ProblemsOf(run), ElementsAre(HasSubstr("is tagged manual")));
  run = run_;
  run.labels.clear();
  EXPECT_THAT(ProblemsOf(run), ElementsAre("no label of kAfterExtra was read"));
}

TEST_F(TreeChecksTest, ACheckThatTheDriverLeavesOutIsRejected) {
  for (const auto &[list, labels] : run_.left_out) {
    TreeCheckRun run = run_;
    run.left_out[list] = {run_.labels.front()};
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

TEST_F(TestSizesTest, TheJobsCoverEverySizeAndTag) {
  EXPECT_THAT(tags_, UnorderedElementsAre("manual", "xfstests", "clang_tidy",
                                          "llvm_static_analyzer"));
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_), IsEmpty());
}

TEST_F(TestSizesTest, AHoleIsRejected) {
  EXPECT_THAT(
      TestSizeProblems(
          CiEditedFrom("presubmit", {"--sizes=small,medium", "--sizes=small"}),
          tags_),
      ElementsAre(HasSubstr("the sizes the two jobs run")));
  EXPECT_THAT(TestSizeProblems(
                  CiEditedFrom("clang-tidy", {.old_text = "--tag=clang_tidy",
                                              .new_text = "--tag=other"}),
                  tags_),
              Contains("no job clang-tidy runs every test tagged clang_tidy"));
  for (std::string_view job : {"presubmit", "full", "xfstests"}) {
    EXPECT_THAT(
        TestSizeProblems(CiEditedFrom(job, {"github.event_name != 'push'",
                                            "github.event_name == 'push'"}),
                         tags_),
        ElementsAre(
            absl::StrCat(job, " does not run on the nightly (kernels success)"),
            absl::StrCat(job,
                         " does not run on the nightly (kernels failure)")));
  }
  EXPECT_THAT(TestSizeProblems(CiEditedFrom("full", {.old_text = "  full:\n",
                                                     .new_text = "  other:\n"}),
                               tags_),
              Contains(HasSubstr("full does not run on the nightly")));
  tags_.emplace_back("slow");
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_),
              ElementsAre(HasSubstr("the driver leaves out")));
  EXPECT_THAT(DriverLeftOutTags("no query"), IsEmpty());
  EXPECT_THAT(DriverLeftOutTags(R"(kClangTidyTag = "x")"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
