// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/release/versions.h"

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(Versions, ADevVersionIsTheModulesAndAReleaseIsExactly) {
  EXPECT_TRUE(VersionsAgree("0.2.0", "0.2.0-dev"));
  EXPECT_TRUE(VersionsAgree("0.2.0", "0.2.0"));
  EXPECT_FALSE(VersionsAgree("0.1.0", "0.2.0-dev"));
  EXPECT_FALSE(VersionsAgree("0.2.0", "0.2.1"));
  EXPECT_FALSE(VersionsAgree("0.2.0-dev", "0.2.0"));
  EXPECT_FALSE(VersionsAgree("0.1.0", "0.2.0"));
  EXPECT_FALSE(VersionsAgree("", "0.2.0"));
  // Shorter than the suffix there is none to take off.
  EXPECT_TRUE(VersionsAgree("1", "1"));
  EXPECT_FALSE(VersionsAgree("1", "-dev"));
}

}  // namespace
}  // namespace dcfs
