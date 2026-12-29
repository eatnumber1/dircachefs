// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// No proof for any number of nodeids, lookups and opens: none tried. It needs
// an invariant of the whole machine, and a prover that keeps one over dcfs's
// hash tables. Within the bounds below nothing is left out: every state is
// looked at.
#include "dcfs/testonly/lifetime_machine.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "bedrock/state_machine/state_machine.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

using Nodeid = LifetimeMachine::Nodeid;
using State = LifetimeMachine::State;

// More than any run has.
constexpr size_t kMostStates = 5'000'000;

// The numbers of states are those that TLC finds for formal/lifetime.tla with
// the same bounds (formal/README.md): the two share no code.
struct Run {
  std::string_view name;
  LifetimeMachine::Options options;
  size_t states;
};

class LifetimeMachineRuns : public ::testing::TestWithParam<Run> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(LifetimeMachineRuns, HoldAndHaveAsManyStatesAsTheModel) {
  EXPECT_THAT(bedrock::CheckMachine(LifetimeMachine(GetParam().options),
                                    LifetimeMachine::Start(),
                                    LifetimeMachine::Claims(), kMostStates),
              IsOkAndHolds(GetParam().states));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    All, LifetimeMachineRuns,
    ::testing::Values(
        // MC_lifetime.cfg, MC_lifetime_destroy_opens.cfg and
        // MC_lifetime_recovery.cfg.
        Run{.name = "Lifetime", .options = {}, .states = 404052},
        Run{.name = "DestroyWithOpens",
            .options = {.max_opens = 1, .destroy_with_opens = true},
            .states = 110745},
        Run{.name = "Recovery",
            .options = {.max_lookups = 1, .max_opens = 1, .max_crashes = 2},
            .states = 33108},
        // A name can go that a failed relink gave.
        Run{.name = "ThreeNodeids",
            .options = {.ids = 3, .max_opens = 1, .max_crashes = 0},
            .states = 2647974}),
    bedrock::CaseName());

// The names of the claims that do not hold of `state`.
std::vector<std::string> Broken(const State &state) {
  std::vector<std::string> broken;
  for (auto &claim : LifetimeMachine::Claims().always) {
    if (!claim.holds(state)) broken.emplace_back(claim.name);
  }
  return broken;
}

// The start, with one nodeid as given, for the first object.
State With(Nodeid id) {
  State state = LifetimeMachine::Start();
  id.object = 0;
  state.ids[0] = id;
  state.next_id = 1;
  return state;
}

// A state that breaks one claim alone: no claim is one that always holds.
struct Bad {
  std::string_view name;
  State state;
};

class LifetimeMachineClaims : public ::testing::TestWithParam<Bad> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(LifetimeMachineClaims, AreBrokenByAState) {
  EXPECT_THAT(Broken(GetParam().state), ElementsAre(GetParam().name));
}

State WithADeadObject() {
  State state = With({.row = true});
  state.names[0] = LifetimeMachine::kNoObject;
  state.objects[0] = LifetimeMachine::Object::kDead;
  return state;
}

State ToProbeWithoutACut() {
  State state = With({.row = true});
  state.run = LifetimeMachine::Run::kProbing;
  state.queued[0] = true;
  return state;
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    All, LifetimeMachineClaims,
    ::testing::Values(
        // Handed out for another object.
        Bad{"ReferencedServed",
            With({.lookups = 1, .given_for = 1, .row = true, .counted = 1})},
        Bad{"NotRetiredWhileReferenced", With({.lookups = 1,
                                               .given_for = 0,
                                               .row = true,
                                               .counted = 1,
                                               .removed = true})},
        Bad{"WrittenUntilLastForget", With({.lookups = 1,
                                            .given_for = 0,
                                            .wrote = true,
                                            .row = true,
                                            .counted = 1})},
        Bad{"LookupsExact",
            With({.lookups = 1, .given_for = 0, .row = true, .counted = 2})},
        Bad{"NothingLeaks", With({.removed = true})},
        Bad{"RowsNameLiveObjects", WithADeadObject()},
        Bad{"RecoveryIdempotent", ToProbeWithoutACut()}),
    bedrock::CaseName());

// As the claims above, but an unnamed row of a file that nothing has open.
TEST(LifetimeMachineTest, AnUnnamedRowIsSwept) {
  State state = With({.row = true, .unlinked = true});
  EXPECT_THAT(Broken(state), IsEmpty());
  state.names[0] = LifetimeMachine::kNoObject;
  EXPECT_THAT(Broken(state), ElementsAre("UnnamedRowsSwept"));
}

}  // namespace
}  // namespace dcfs
