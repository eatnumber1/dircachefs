// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The push jobs of ci.yml against what this package's sources leave to them:
// the presubmit's checks of the tree and the test driver's tags.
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
using ::testing::ElementsAre;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kPresubmitSource = "PRESUBMIT_SOURCE";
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
      .labels = AfterExtraLabels(FileOf(kPresubmitSource)),
      .left_out = DriverLeftOut(FileOf(kDriverSource)),
  };
};

TEST_F(TreeChecksTest, TheListsAreRead) {
  EXPECT_THAT(run_.labels, SizeIs(Ge(8)));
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

TEST_F(TreeChecksTest, MediumRunsEachOnAPushAndAPullRequest) {
  EXPECT_THAT(ProblemsOf(run_), IsEmpty());
}

TEST_F(TreeChecksTest, AMediumThatRunsLessIsRejected) {
  std::string condition = FindJob(ci_, "medium")->condition;
  ci_ = CiEditedFrom("medium", {.old_text = condition,
                                .new_text = "github.event_name == 'schedule'"});
  EXPECT_THAT(ProblemsOf(run_),
              Contains(HasSubstr("medium does not run on push")));
  ci_ = CiEditedFrom("medium",
                     {.old_text = condition, .new_text = "inputs.other"});
  EXPECT_THAT(ProblemsOf(run_),
              Contains(HasSubstr("medium does not run on push")));
  ci_ =
      CiEditedFrom("kernels", {.old_text = "github.event_name != 'schedule'",
                               .new_text = "github.event_name == 'schedule'"});
  EXPECT_THAT(ProblemsOf(run_),
              Contains(HasSubstr("medium does not run on push")));
  ci_ = CiEditedFrom("medium",
                     {.old_text = "--shard=${{ matrix.shard }}/3\n",
                      .new_text = "--shard=${{ matrix.shard }}/3 --tag=x\n"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("no unfiltered")));
  ci_ = CiEditedFrom(
      "medium", {.old_text = "shard: [0, 1, 2]", .new_text = "shard: [0, 1]"});
  EXPECT_THAT(ProblemsOf(run_), ElementsAre(HasSubstr("three shards")));
  ci_ = ParseWorkflow("jobs:\n");
  EXPECT_THAT(ProblemsOf(run_), ElementsAre("no medium or kernels job"));
  ci_ = ParseWorkflow("jobs:\n  medium:\n");
  EXPECT_THAT(ProblemsOf(run_), ElementsAre("no medium or kernels job"));
}

TEST_F(TreeChecksTest, ACheckThatMediumWouldNotRunIsRejected) {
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
      {.old_text = "name = \"totw_citations_test\",\n    size = \"small\",",
       .new_text = "name = \"totw_citations_test\",\n    size = \"large\","});
  EXPECT_THAT(ProblemsOf(run),
              ElementsAre(HasSubstr("is not small or medium")));
  run.build =
      Edited(run_.build,
             {.old_text = "name = \"gpl_link_test\",\n    size = \"small\",\n",
              .new_text = "name = \"gpl_link_test\",\n    size = \"small\",\n"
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

TEST_F(TestSizesTest, ThePushJobsCoverEverySizeAndTag) {
  EXPECT_THAT(tags_, UnorderedElementsAre("manual", "xfstests", "clang_tidy",
                                          "llvm_static_analyzer"));
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_), IsEmpty());
}

TEST_F(TestSizesTest, AHoleIsRejected) {
  EXPECT_THAT(TestSizeProblems(CiEditedFrom("medium", {"--sizes=small,medium",
                                                       "--sizes=small"}),
                               tags_),
              ElementsAre(HasSubstr("the sizes the push jobs run")));
  EXPECT_THAT(TestSizeProblems(
                  CiEditedFrom("clang-tidy", {.old_text = "--tag=clang_tidy",
                                              .new_text = "--tag=other"}),
                  tags_),
              Contains("no job clang-tidy runs every test tagged clang_tidy"));
  tags_.emplace_back("slow");
  EXPECT_THAT(TestSizeProblems(WorkflowOf(kCi), tags_),
              ElementsAre(HasSubstr("the driver leaves out")));
  EXPECT_THAT(DriverLeftOutTags("no query"), IsEmpty());
  EXPECT_THAT(DriverLeftOutTags(R"(kClangTidyTag = "x")"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
