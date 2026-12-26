// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_workflow/rotation.h"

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
using ::testing::HasSubstr;
using ::testing::IsEmpty;

class RotationTest : public testing::Test {
 protected:
  Problems ProblemsOf(std::string_view text) const {
    return RotationProblems(ParseWorkflow(text), ci_);
  }
  Problems With(const Edit &edit) const {
    return ProblemsOf(Edited(text_, edit));
  }

  std::string text_ = FileOf(kRotation);
  Workflow ci_ = WorkflowOf(kCi);
};

TEST_F(RotationTest, TheWorkflowIsTheRotation) {
  EXPECT_THAT(ProblemsOf(text_), IsEmpty());
}

struct BadRotation {
  Edit edit;
  std::string_view problem;
};

TEST_F(RotationTest, AChoiceByChanceOrByAClockIsRejected) {
  constexpr std::string_view kGroup = R"(--group "$GROUP/7" --out mutants.json)";
  constexpr std::string_view kSeeded =
      R"(--group "$GROUP/7" --seed ${{ github.run_number }} --out mutants.json)";
  EXPECT_THAT(With({kGroup, kSeeded}), Contains(HasSubstr("uses --seed")));
  EXPECT_THAT(With({kGroup, kSeeded}), Contains(HasSubstr("uses run_number")));
  for (std::string_view flag : {"--max-mutants", "--per-function", "--sample",
                                "--all"}) {
    std::string generate = absl::StrCat("generate --lang tla ", flag, " 9\n");
    EXPECT_THAT(With({"generate --lang tla\n", generate}),
                Contains(HasSubstr(absl::StrCat("uses ", flag))));
  }
  EXPECT_THAT(With({"run --tier small", "run --tier small --time-budget 300"}),
              Contains(HasSubstr("uses --time-budget")));
}

TEST_F(RotationTest, ABadWorkflowIsRejected) {
  const std::vector<BadRotation> bad = {
      {{R"( -d "$created")", ""}, "weekday"},
      {{"--jq .created_at", "--jq .run_number"}, "created_at"},
      {{"+%u", "+%j"}, "weekday"},
      {{R"(- cron: "23 3 * * *")", R"(- cron: "23 3 * * 0")"}, "every day"},
      {{R"(        default: "")", R"(        default: "1")"},
       "no group input"},
      {{"          - {lang: tla, shard: 23, shards: 23}\n", ""},
       "tla shards are not 1..N"},
      {{"            bazel-kernels-v1-plain-\n",
        "            bazel-kernels-v1-other-\n"},
       "newest plain kernels"},
      {{"--trim-disk-cache ~/.cache/bazel-disk-cache", ""},
       "leaves what its mutants built"},
      {{"--manifest-out rotation-cpp", "--summary-out rotation-cpp"},
       "manifest"},
      {{"max-parallel: 6", "max-parallel: 8"}, "max-parallel"},
      {{"max-parallel: 6", "max-parallel: 5"}, "hours"},
      {{"timeout-minutes: 350", "timeout-minutes: 360"}, "timeout-minutes"},
      {{"GROUP: ${{ needs.group.outputs.group }}", "GROUP: 1"},
       "take the group from the first job"},
      {{"- name: Link the kernel cache into the disk cache",
        "- name: Link the kernels"},
       "Link the kernel cache"},
      {{"build --experimental_disk_cache_gc_max_size=0", ""},
       "trim the disk cache"},
      {{"Disk left after the mutants", "Disk"}, "how much disk"},
      {{"set -euo pipefail\n          mkdir -p groups", "mkdir -p groups"},
       "pipefail"},
      {{"-D \"groups/$g\"\n", "-D \"groups/$g\" || continue\n"}, "swallows"},
      {{"per_page=100\")\n", "per_page=100\" | jq .\n"}, "piped into jq"},
      {{"- name: Fetch the latest earlier result of each group",
        "- name: Fetch"},
       "no step that fetches"},
      {{"needs: [group, mutate]", "needs: group"}, "does not wait"},
      {{"name: badge-mutation", "name: badge"}, "the mutation badge"},
      {{"\n  report:\n", "\n  reports:\n"}, "no job report"},
  };
  for (const BadRotation &rotation : bad) {
    EXPECT_THAT(With(rotation.edit), Contains(HasSubstr(rotation.problem)))
        << rotation.edit.old_text;
  }
}

TEST_F(RotationTest, AShardThatWouldPassFourHoursIsRejected) {
  EXPECT_THAT(ProblemsOf(absl::StrReplaceAll(text_, {{"shards: 5}",
                                                      "shards: 4}"}})),
              Contains(HasSubstr("cpp shards are not 1..N")));
  std::string four = Edited(
      text_, {"          - {lang: cpp, shard: 5, shards: 5}\n", ""});
  EXPECT_THAT(
      ProblemsOf(absl::StrReplaceAll(four, {{"shards: 5}", "shards: 4}"}})),
      Contains(HasSubstr("a cpp shard of 4 takes")));
}

TEST_F(RotationTest, AReportThatDoesNotCompareIsRejected) {
  EXPECT_THAT(ProblemsOf(absl::StrReplaceAll(
                  text_, {{"mutate.py rotation", "mutate.py report"}})),
              Contains(HasSubstr("`mutate.py rotation`")));
}

TEST_F(RotationTest, APresubmitShardThatIsNotRestoredIsRejected) {
  ci_ = CiEditedFrom("presubmit", {"shard: [0, 1, 2]", "shard: [0, 1, 2, 3]"});
  EXPECT_THAT(ProblemsOf(text_),
              ElementsAre("the rotation does not restore the disk cache of "
                          "presubmit shard 3"));
  ci_ = CiEditedFrom("presubmit", {"shard: [0, 1, 2]", "shard: x"});
  EXPECT_THAT(ProblemsOf(text_), ElementsAre(HasSubstr("no `shard: [...]`")));
}

}  // namespace
}  // namespace dcfs
