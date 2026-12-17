// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/test_environment.h: a variable of the environment read, or why not.
#include "tools/test_environment.h"

#include <optional>
#include <string>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using dcfs::EnvironmentVariableOf;
using dcfs::RequiredVariable;
using dcfs::TestVariable;
using dcfs::VariableOrFail;
using Environment = absl::flat_hash_map<std::string, std::string>;

TEST(TestEnvironmentTest, AVariableThatIsSetHasItsValue) {
  absl::StatusOr<Environment> environment = Environment{{"A", "1"}};
  EXPECT_THAT(EnvironmentVariableOf(environment, "A"),
              IsOkAndHolds(std::optional<std::string>("1")));
}

TEST(TestEnvironmentTest, AVariableThatIsNotSetHasNoValue) {
  absl::StatusOr<Environment> environment = Environment{{"A", "1"}};
  EXPECT_THAT(EnvironmentVariableOf(environment, "B"),
              IsOkAndHolds(std::optional<std::string>()));
}

TEST(TestEnvironmentTest, AnEnvironmentThatCannotBeReadIsAnError) {
  absl::StatusOr<Environment> environment = absl::InternalError("unreadable");
  EXPECT_THAT(EnvironmentVariableOf(environment, "A"),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(TestEnvironmentTest, AnErrorIsATestFailureNotAnUnsetVariable) {
  std::optional<std::string> value;
  EXPECT_NONFATAL_FAILURE(
      value = VariableOrFail(absl::InternalError("unreadable")),
      "cannot read the environment");
  EXPECT_EQ(value, std::nullopt);
}

TEST(TestEnvironmentTest, TheProcessEnvironmentHasTestTmpdir) {
  EXPECT_TRUE(TestVariable("TEST_TMPDIR").has_value());
  EXPECT_EQ(TestVariable("DCFS_NO_SUCH_VARIABLE"), std::nullopt);
  EXPECT_NE(RequiredVariable("TEST_TMPDIR"), "");
}

TEST(TestEnvironmentTest, ARequiredVariableThatIsNotSetFailsTheTest) {
  std::string value = "x";
  EXPECT_NONFATAL_FAILURE(value = RequiredVariable("DCFS_NO_SUCH_VARIABLE"),
                          "is not set");
  EXPECT_EQ(value, "");
}

}  // namespace
