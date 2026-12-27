// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A library that only a proof's `bitcode` reads is not built as native code.
// `//...` names every target without the tag `manual`: the proofs' 4,000
// libraries were compiled, archived and linked in each whole build, and nothing
// read the result. The genquery lists those without the tag.
#include <string>

#include "absl/status/status_matchers.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

using ::absl_testing::IsOkAndHolds;

TEST(ProofLibrariesTest, NoneIsBuiltNatively) {
  EXPECT_THAT(dcfs::ReadFileToString(dcfs::RequiredVariable("BUILT_NATIVELY")),
              IsOkAndHolds(::testing::IsEmpty()))
      << "libraries that a `bitcode` reads and `//...` builds; fix: give each "
         "`tags = NOT_BUILT_NATIVELY` (//bedrock/proof:bitcode.bzl)";
}

}  // namespace
