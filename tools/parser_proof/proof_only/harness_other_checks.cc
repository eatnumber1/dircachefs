// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of gtest that proved_test.h does not redefine, each false for some
// value in a PROOF: crux must not pass over one in silence.
#include <cstdint>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/parser_proof/proved_test.h"

namespace dcfs {
namespace {

using ::testing::Eq;

constexpr uint32_t kOne = 7;  // of the values

// What crux does check, so that no run is refused for having no goal.
uint32_t AnyChecked() {
  uint32_t value = Any32("value");
  EXPECT_EQ(value, value);
  return value;
}

PROOF(OtherChecks, ExpectNe) { EXPECT_NE(AnyChecked(), kOne); }
PROOF(OtherChecks, ExpectThat) { EXPECT_THAT(AnyChecked(), Eq(kOne)); }
PROOF(OtherChecks, AssertEq) { ASSERT_EQ(AnyChecked(), kOne); }
PROOF(OtherChecks, AddFailure) {
  if (AnyChecked() == kOne) ADD_FAILURE();
}

}  // namespace
}  // namespace dcfs
