// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof, and none tried: a configuration is absl::btree_sets of std::string,
// and a line is made of such strings; crux-llvm copies no std::string.
#include "formal/spec_check/subsumed_runs.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::StartsWith;

ConfiguredRun Plain(std::string_view name) {
  return {.run = {.spec = "formal/MC.tla",
                  .config = "formal/x.cfg",
                  .sources = {"formal/dcfs.tla"},
                  .target = {.name = std::string(name),
                             .outcome = "",
                             .fails = false,
                             .workers = "4"}},
          .invariants = {"TypeOK", "Safe"},
          .properties = {"Live"},
          .view = "",
          .others = {"constant Mode \"seq\""}};
}

ConfiguredRun Viewed(std::string_view name) {
  ConfiguredRun run = Plain(name);
  run.view = "V";
  return run;
}

// Whether the run `b`, which has that name, stands for `a`.
bool Stands(const ConfiguredRun &a, const ConfiguredRun &b) {
  return std::ranges::any_of(
      SubsumedRuns({{a, b}}), [](const std::string &line) {
        return absl::StartsWith(line, "a is subsumed by b: ");
      });
}

TEST(SubsumedRunsTest, ARunWithNoViewStandsForAViewedOne) {
  EXPECT_THAT(SubsumedRuns({{Viewed("a"), Plain("b")}}),
              ElementsAre("a is subsumed by b: the same spec, constants and "
                          "constraints, no fewer invariants and properties, "
                          "and no VIEW or the same one; fix: delete a, with a "
                          "Weakens line that names b"));
  EXPECT_THAT(SubsumedRuns({{Plain("a"), Viewed("b")}}),
              ElementsAre(StartsWith("b is subsumed by a: ")));
}

TEST(SubsumedRunsTest, EqualRunsAreOnePairWhateverTheirWorkers) {
  ConfiguredRun b = Plain("b");
  b.run.target.workers = "1";
  EXPECT_THAT(SubsumedRuns({{Plain("a"), b}}),
              ElementsAre(StartsWith("a is subsumed by b: ")));
  EXPECT_THAT(SubsumedRuns({{b, Plain("a")}}),
              ElementsAre(StartsWith("a is subsumed by b: ")));
}

TEST(SubsumedRunsTest, MoreChecksStandForFewerAndNotTheOtherWay) {
  ConfiguredRun more = Plain("b");
  more.invariants.insert("Extra");
  more.properties.insert("Extra2");
  EXPECT_TRUE(Stands(Viewed("a"), more));
  ConfiguredRun no_safe = Plain("b");
  no_safe.invariants.erase("Safe");
  EXPECT_FALSE(Stands(Plain("a"), no_safe));
  ConfiguredRun no_live = Plain("b");
  no_live.properties.clear();
  EXPECT_FALSE(Stands(Plain("a"), no_live));
}

TEST(SubsumedRunsTest, AViewStandsOnlyForTheSameWithAsManyWorkers) {
  EXPECT_TRUE(Stands(Viewed("a"), Viewed("b")));
  ConfiguredRun other_view = Viewed("b");
  other_view.view = "W";
  EXPECT_FALSE(Stands(Viewed("a"), other_view));
  ConfiguredRun other_workers = Viewed("b");
  other_workers.run.target.workers = "1";
  EXPECT_FALSE(Stands(Viewed("a"), other_workers));
  EXPECT_FALSE(Stands(Plain("a"), Viewed("b")));
}

TEST(SubsumedRunsTest, ADifferentModelOrOutcomeIsNoPair) {
  ConfiguredRun spec = Plain("b");
  spec.run.spec = "formal/MC2.tla";
  ConfiguredRun sources = Plain("b");
  sources.run.sources.clear();
  ConfiguredRun outcome = Plain("b");
  outcome.run.target.outcome = "tlc_args= -x";
  ConfiguredRun constant = Plain("b");
  constant.others = {"constant Mode \"par\""};
  ConfiguredRun symmetry = Plain("b");
  symmetry.others.insert("symmetry S ");
  for (const ConfiguredRun &b : {spec, sources, outcome, constant, symmetry}) {
    EXPECT_THAT(SubsumedRuns({{Plain("a"), b}}), IsEmpty());
  }
}

TEST(SubsumedRunsTest, AnExpectedFailureNeedsTheSameChecksAndView) {
  auto failing = [](ConfiguredRun run) {
    run.run.target.fails = true;
    return run;
  };
  EXPECT_TRUE(Stands(failing(Plain("a")), failing(Plain("b"))));
  EXPECT_FALSE(Stands(failing(Viewed("a")), failing(Plain("b"))));
  ConfiguredRun more = failing(Plain("b"));
  more.invariants.insert("Extra");
  EXPECT_FALSE(Stands(failing(Plain("a")), more));
  more = failing(Plain("b"));
  more.properties.insert("Extra");
  EXPECT_FALSE(Stands(failing(Plain("a")), more));
}

TEST(ViewsWithoutTheirCheckTest, AViewOfDcfsNeedsTheProperty) {
  ConfiguredRun checked = Viewed("b");
  checked.properties.insert("EpochSnapshotCurrent");
  ConfiguredRun known_bug = Viewed("d");
  known_bug.run.config = "formal/known_bugs/d.cfg";
  EXPECT_THAT(
      ViewsWithoutTheirCheck(
          {{Viewed("a"), Viewed("again"), checked, Plain("c"), known_bug}}),
      ElementsAre("formal/x.cfg has a VIEW and does not check "
                  "EpochSnapshotCurrent; fix: add EpochSnapshotCurrent to its "
                  "PROPERTIES; see formal/MC.tla, EpochView"));
}

ConfiguredRun ViewedOfAnother(std::string_view spec) {
  ConfiguredRun run = Viewed("a");
  run.run.spec = spec;
  run.run.sources.clear();
  run.properties.clear();
  return run;
}

TEST(ViewsWithoutTheirCheckTest, AViewThatNobodyCountedIsRefused) {
  ConfiguredRun plain = ViewedOfAnother("formal/other.tla");
  plain.run.config = "formal/y.cfg";
  plain.view = "";
  EXPECT_THAT(
      ViewsWithoutTheirCheck({{ViewedOfAnother("formal/other.tla"), plain}}),
      ElementsAre(StartsWith("formal/x.cfg has a VIEW, and nothing shows that "
                             "the view of formal/other.tla is exact; fix: ")));
}

TEST(ViewsWithoutTheirCheckTest, ACountedViewPassesWithNoTemporalProperty) {
  ConfiguredRun counted = ViewedOfAnother("formal/nfs_removal.tla");
  EXPECT_THAT(ViewsWithoutTheirCheck({{counted}}), IsEmpty());
  counted.properties.insert("Live");
  EXPECT_THAT(ViewsWithoutTheirCheck({{counted}}),
              ElementsAre("formal/x.cfg has a VIEW and checks the temporal "
                          "property Live; fix: check it in a configuration "
                          "with no VIEW"));
}

}  // namespace
}  // namespace dcfs
