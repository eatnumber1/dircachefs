// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The code that a proof gives an errno (errno_code.h) is Abseil's own.
#include "tools/parser_proof/errno_code.h"

#include "absl/status/status.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(ErrnoCodeTest, EveryErrnoHasTheCodeThatAbseilGivesIt) {
  constexpr int kMaxErrno =
      4095;  // include/linux/err.h:MAX_ERRNO (Linux v6.18)
  for (int error = 0; error <= kMaxErrno; ++error) {
    EXPECT_EQ(ErrnoCode(error), absl::ErrnoToStatusCode(error)) << error;
  }
}

}  // namespace
}  // namespace dcfs
