// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //bedrock stands under every other package: none of its C++ targets depends
// on a C++ target of this repository outside it. $BEDROCK_DEPS is the genquery
// //tools:bedrock_deps, which prints each such dependency.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

TEST(BedrockDepsTest, NoneIsOutsideBedrock) {
  ASSERT_OK_AND_ASSIGN(std::string outside,
                       ReadFileToString(RequiredVariable("BEDROCK_DEPS")));
  EXPECT_EQ(outside, "")
      << "a target of //bedrock depends on these; move what it needs to "
         "//bedrock, or the target out of it";
}

}  // namespace
}  // namespace dcfs
