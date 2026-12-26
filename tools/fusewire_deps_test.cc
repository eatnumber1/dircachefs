// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //fusewire is to be a project of its own: none of its libraries depends on a
// C++ target of this repository outside it and //bedrock. $FUSEWIRE_DEPS is the
// genquery //tools:fusewire_deps, which prints each such dependency.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

TEST(FusewireDepsTest, NoneIsOutsideFusewireAndBedrock) {
  ASSERT_OK_AND_ASSIGN(std::string outside,
                       ReadFileToString(RequiredVariable("FUSEWIRE_DEPS")));
  EXPECT_EQ(outside, "")
      << "a library of //fusewire depends on these; move what it needs "
         "to //bedrock or //fusewire, or the library out of it";
}

}  // namespace
}  // namespace dcfs
