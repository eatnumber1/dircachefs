// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/environment.h"

#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs::testonly {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Pair;

TEST(EnvironmentTest, GetFindsAVariableAndNothingForAnotherName) {
  Environment environment({{"A", "1"}, {"B", ""}});
  EXPECT_EQ(environment.Get("A"), "1");
  EXPECT_EQ(environment.Get("B"), "");
  EXPECT_EQ(environment.Get("C"), std::nullopt);
}

TEST(EnvironmentTest, WithReplacesOrAddsAndLeavesTheOriginal) {
  Environment original({{"A", "1"}});
  Environment changed = original.With("A", "2").With("B", "3");
  EXPECT_EQ(original.Get("A"), "1");
  EXPECT_EQ(original.Get("B"), std::nullopt);
  EXPECT_EQ(changed.Get("A"), "2");
  EXPECT_EQ(changed.Get("B"), "3");
}

TEST(EnvironmentTest, WithoutRemovesAndLeavesTheOriginal) {
  Environment original({{"A", "1"}, {"B", "2"}});
  Environment changed = original.Without("A").Without("absent");
  EXPECT_EQ(original.Get("A"), "1");
  EXPECT_EQ(changed.Get("A"), std::nullopt);
  EXPECT_EQ(changed.Get("B"), "2");
}

TEST(EnvironmentTest, EntriesAreOrderedByName) {
  Environment environment({{"B", "2"}, {"A", "1"}});
  EXPECT_THAT(environment.Entries(),
              ElementsAre(Pair("A", "1"), Pair("B", "2")));
}

TEST(EnvironmentTest, FromEntriesSplitsAtTheFirstEqualsSign) {
  Environment environment =
      Environment::FromAssignments({"A=1", "B=x=y", "C="});
  EXPECT_EQ(environment.Get("A"), "1");
  EXPECT_EQ(environment.Get("B"), "x=y");
  EXPECT_EQ(environment.Get("C"), "");
}

TEST(EnvironmentTest, TheProcessEnvironmentHasWhatBazelSetsForATest) {
  ASSERT_OK_AND_ASSIGN(Environment environment, EnvironmentOfThisProcess());
  EXPECT_NE(environment.Get("TEST_TMPDIR"), std::nullopt);
}

TEST(EnvironmentTest, TheValueOfAVariableIsEmptyWhenItIsUnset) {
  ASSERT_OK_AND_ASSIGN(Environment environment, EnvironmentOfThisProcess());
  ASSERT_OK_AND_ASSIGN(std::string tmpdir,
                       EnvironmentValueOfThisProcess("TEST_TMPDIR"));
  EXPECT_THAT(tmpdir, testing::Not(testing::IsEmpty()));
  EXPECT_EQ(tmpdir, environment.Get("TEST_TMPDIR"));
  EXPECT_THAT(EnvironmentValueOfThisProcess("NO_SUCH_VARIABLE_IN_THIS_TEST"),
              IsOkAndHolds(""));
}

// /proc/self/environ cannot be made unreadable without root, so the value is
// read from an environment that is an error, as EnvironmentOfThisProcess
// returns one.
TEST(EnvironmentTest, TheValueOfAnUnreadableEnvironmentIsItsError) {
  absl::StatusOr<Environment> unreadable =
      absl::InternalError("cannot read /proc/self/environ");
  EXPECT_THAT(ValueInEnvironment(unreadable, "TEST_TMPDIR"),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("environ")));
  absl::StatusOr<Environment> readable = Environment({{"A", "1"}});
  EXPECT_THAT(ValueInEnvironment(readable, "A"), IsOkAndHolds("1"));
  EXPECT_THAT(ValueInEnvironment(readable, "B"), IsOkAndHolds(""));
}

}  // namespace
}  // namespace dcfs::testonly
