// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lifetime table's walk (lifetime_walk.h): its own checks pass at both
// caps, each reaches the branches it is there for, and it is the same
// walk every time (its log is what //formal:life_walk_*_test validate, and
// a Bazel action's output must not vary). Prints the walk's size.
#include "dcfs/testonly/lifetime_walk.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::Gt;
using ::testing::IsSupersetOf;
using ::testing::Key;
using ::testing::Not;
using ::testing::Pair;

TEST(LifetimeWalkTest, IsTheSameEveryTime) {
  ASSERT_OK_AND_ASSIGN(std::vector<LifetimeWalk> first, WalkBothCaps());
  ASSERT_OK_AND_ASSIGN(std::vector<LifetimeWalk> second, WalkBothCaps());
  ASSERT_EQ(first.size(), second.size());
  for (size_t i = 0; i < first.size(); ++i) {
    EXPECT_EQ(first[i].log, second[i].log) << "walk " << i;
  }
}

TEST(LifetimeWalkTest, GivesEveryInputAModelStepMakes) {
  ASSERT_OK_AND_ASSIGN(std::vector<LifetimeWalk> walks, WalkBothCaps());
  std::vector<std::string> given;
  for (const LifetimeWalk &walk : walks) {
    for (const auto &[name, count] : walk.inputs) given.push_back(name);
  }
  // Every input but TmpfileUndone, which undoes a TMPFILE never replied:
  // no model step.
  EXPECT_THAT(given,
              IsSupersetOf({"EntryReplied", "WritableOpenBegan", "RowGivenBack",
                            "RecordNamed", "LastReleased", "HoldResult",
                            "Retired", "Forgot", "ForgotBatch", "Destroyed"}));
  EXPECT_THAT(given, Not(Contains("TmpfileUndone")));
}

TEST(LifetimeWalkTest, MeetsEveryEffectButAnUndercount) {
  ASSERT_OK_AND_ASSIGN(std::vector<LifetimeWalk> walks, WalkBothCaps());
  std::vector<std::string> met;
  for (const LifetimeWalk &walk : walks) {
    for (const auto &[name, count] : walk.effects) met.push_back(name);
  }
  // LogUndercount: the kernel never forgets more than it was handed
  // (lifetime.tla's ForgetKnown), and the fake forgets only that.
  EXPECT_THAT(met, IsSupersetOf({"CloseFd", "KeepRecord", "DropRecord",
                                 "OpenHold", "HoldCapReached", "LastLookupGone",
                                 "Reconcile", "ForgetWarnings", "Noted"}));
  EXPECT_THAT(met, Not(Contains("LogUndercount")));
}

TEST(LifetimeWalkTest, ReachesTheBranchesTheForgedRequestsSeldomReach) {
  ASSERT_OK_AND_ASSIGN(std::vector<LifetimeWalk> walks, WalkBothCaps());
  ASSERT_EQ(walks.size(), 2u);
  // A cap of one: a hold opened, a hold that failed, and an unrecorded
  // relink's row given back at the record's last FORGET.
  EXPECT_THAT(walks[0].effects, Contains(Pair("OpenHold", Gt(0))));
  EXPECT_GT(walks[0].holds_failed, 0);
  EXPECT_GT(walks[0].named_rows_given_back, 0);
  EXPECT_EQ(walks[0].cap_reached, 0);
  // A cap of none: every last release of a written file at the cap.
  EXPECT_GT(walks[1].cap_reached, 0);
  EXPECT_THAT(walks[1].effects, Not(Contains(Key("OpenHold"))));
  for (const LifetimeWalk &walk : walks) {
    absl::PrintF(
        "cap walk: %d states, %d edges, %d traces, %d lines, %d bytes; "
        "%d holds failed, %d at the cap, %d named rows given back\n",
        walk.states, walk.edges, walk.traces, walk.lines, walk.log.size(),
        walk.holds_failed, walk.cap_reached, walk.named_rows_given_back);
  }
}

}  // namespace
}  // namespace dcfs
