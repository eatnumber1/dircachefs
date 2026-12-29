// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/test_environment.h: a variable of the environment.
#include "tools/test_environment.h"

#include <optional>
#include <string>

#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

namespace {

using dcfs::RequiredVariable;
using dcfs::TestVariable;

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
