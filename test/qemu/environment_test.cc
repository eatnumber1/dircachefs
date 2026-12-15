// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/environment.h"

#include <optional>

#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs::testonly {
namespace {

using ::testing::ElementsAre;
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
  EXPECT_THAT(EnvironmentValueOfThisProcess("TEST_TMPDIR"),
              testing::Not(testing::IsEmpty()));
  EXPECT_EQ(EnvironmentValueOfThisProcess("TEST_TMPDIR"),
            environment.Get("TEST_TMPDIR"));
  EXPECT_EQ(EnvironmentValueOfThisProcess("NO_SUCH_VARIABLE_IN_THIS_TEST"), "");
}

}  // namespace
}  // namespace dcfs::testonly
