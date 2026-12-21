// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lifetime table's walk (lifetime_walk.h): its own checks pass at both
// caps, each reaches the branches it is there for, it has the size it had,
// and it is the same walk every time (its log is what
// //formal:life_walk_*_test validate, and a Bazel action's output must not
// vary). Prints the walk's size.
#include "dcfs/testonly/lifetime_walk.h"

#include <cstddef>
#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::Gt;
using ::testing::IsSupersetOf;
using ::testing::Key;
using ::testing::Not;
using ::testing::Pair;
using ::testing::SizeIs;

// The walks, made once for the test binary: a walk takes seconds, and many
// more under the sanitizers (test/qemu/guest_limits.bzl's row of this test).
const absl::StatusOr<std::vector<LifetimeWalk>> &Walks() {
  static const absl::NoDestructor<absl::StatusOr<std::vector<LifetimeWalk>>>
      kWalks(WalkBothCaps());
  return *kWalks;
}

TEST(LifetimeWalkTest, IsTheSameEveryTime) {
  ASSERT_THAT(Walks().status(), IsOk());
  absl::StatusOr<std::vector<LifetimeWalk>> again = WalkBothCaps();
  ASSERT_THAT(again.status(), IsOk());
  ASSERT_EQ(Walks()->size(), again->size());
  for (size_t i = 0; i < again->size(); ++i) {
    EXPECT_EQ((*Walks())[i].log, (*again)[i].log) << "walk " << i;
  }
}

// The size of the graph and of its covering walk, per cap, as the walk of
// 2026-12-21 found them: a change to the table, to what the fake offers
// (Enabled, Candidates) or to the bounds that grows or shrinks the walk
// shows here, and is a deliberate edit of these numbers, not a quiet one.
TEST(LifetimeWalkTest, HasTheSizeItHad) {
  ASSERT_THAT(Walks().status(), IsOk());
  ASSERT_THAT(*Walks(), SizeIs(2));
  const LifetimeWalk &cap_one = (*Walks())[0];
  const LifetimeWalk &cap_none = (*Walks())[1];
  EXPECT_EQ(cap_one.states, 105);
  EXPECT_EQ(cap_one.edges, 714);
  EXPECT_EQ(cap_one.traces, 194);
  EXPECT_EQ(cap_none.states, 83);
  EXPECT_EQ(cap_none.edges, 536);
  EXPECT_EQ(cap_none.traces, 162);
}

TEST(LifetimeWalkTest, GivesEveryInputAModelStepMakes) {
  ASSERT_THAT(Walks().status(), IsOk());
  std::vector<std::string> given;
  for (const LifetimeWalk &walk : *Walks()) {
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
  ASSERT_THAT(Walks().status(), IsOk());
  std::vector<std::string> met;
  for (const LifetimeWalk &walk : *Walks()) {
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
  ASSERT_THAT(Walks().status(), IsOk());
  ASSERT_THAT(*Walks(), SizeIs(2));
  const LifetimeWalk &cap_one = (*Walks())[0];
  const LifetimeWalk &cap_none = (*Walks())[1];
  // A cap of one: a hold opened, a hold that failed, and an unrecorded
  // relink's row given back at the record's last FORGET.
  EXPECT_THAT(cap_one.effects, Contains(Pair("OpenHold", Gt(0))));
  EXPECT_GT(cap_one.holds_failed, 0);
  EXPECT_GT(cap_one.named_rows_given_back, 0);
  EXPECT_EQ(cap_one.cap_reached, 0);
  // A cap of none: every last release of a written file at the cap.
  EXPECT_GT(cap_none.cap_reached, 0);
  EXPECT_THAT(cap_none.effects, Not(Contains(Key("OpenHold"))));
  for (const LifetimeWalk &walk : *Walks()) {
    absl::PrintF(
        "cap walk: %d states, %d edges, %d traces, %d lines, %d bytes; "
        "%d holds failed, %d at the cap, %d named rows given back\n",
        walk.states, walk.edges, walk.traces, walk.lines, walk.log.size(),
        walk.holds_failed, walk.cap_reached, walk.named_rows_given_back);
  }
}

}  // namespace
}  // namespace dcfs
