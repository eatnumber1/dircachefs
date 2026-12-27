// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/write_or_check.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

TEST(WriteOrCheckTest, ReadsTheModeTheRootAndTheRest) {
  ASSERT_OK_AND_ASSIGN(WriteOrCheck write,
                       ParseWriteOrCheck(std::vector<std::string_view>{
                           "a", "--write", "--root=/r", "b"}));
  EXPECT_TRUE(write.write);
  EXPECT_EQ(write.root, "/r");
  EXPECT_THAT(write.arguments, ElementsAre("a", "b"));

  ASSERT_OK_AND_ASSIGN(
      WriteOrCheck check,
      ParseWriteOrCheck(std::vector<std::string_view>{"--check", "--root=."}));
  EXPECT_FALSE(check.write);
}

TEST(WriteOrCheckTest, RefusesAnotherOptionAndAnyButOneMode) {
  using Args = std::vector<std::string_view>;
  EXPECT_THAT(ParseWriteOrCheck(Args{"--check", "--rot=/r"}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no such option: --rot=/r")));
  for (const Args &args :
       {Args{"--root=/r"}, Args{"--root=/r", "--check", "--write"}}) {
    EXPECT_THAT(ParseWriteOrCheck(args),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("give --write or --check")));
  }
}

}  // namespace
}  // namespace dcfs
