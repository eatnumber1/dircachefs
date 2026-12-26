// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/test_arguments.h"

#include <array>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Pair;

TEST(TestArgumentsTest, AreFoundByTheirEnds) {
  static constexpr std::array<std::string_view, 1> kSources = {".cc"};
  static constexpr std::array<std::string_view, 1> kQueries = {".query"};
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       MakeTempDirectory(::testing::TempDir(), "arguments"));
  std::string source = absl::StrCat(directory, "/a.cc");
  ASSERT_THAT(WriteStringToFile(source, "int a;"), IsOk());
  SetTestArguments({source, "no/such.query"});

  EXPECT_THAT(ArgumentsWithSuffix(kSources), ElementsAre(source));
  EXPECT_THAT(ArgumentText("/a.cc"), IsOkAndHolds("int a;"));
  EXPECT_THAT(ArgumentTexts(kSources),
              IsOkAndHolds(ElementsAre(Pair(EndsWith("/a.cc"), "int a;"))));

  EXPECT_THAT(ArgumentText("/b.cc"),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("0 arguments end in /b.cc")));
  EXPECT_THAT(ArgumentTexts(kQueries), StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
