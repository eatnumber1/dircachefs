// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/osv_ignores.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/civil_time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

TEST(OsvIgnoresTest, EveryEntryIsRead) {
  EXPECT_THAT(
      ParseOsvIgnores("# a comment\n"
                      "\n"
                      "[[IgnoredVulns]]\n"
                      "id = \"CVE-1\"  # why\n"
                      "ignoreUntil = 2027-01-06 # when\n"
                      "reason = \"a # in a string\"\n"
                      "  [[IgnoredVulns]]  # another\n"
                      "id=\"CVE-2\"\n"),
      IsOkAndHolds(ElementsAre(
          FieldsAre("CVE-1", absl::CivilDay(2027, 1, 6), "a # in a string"),
          FieldsAre("CVE-2", std::nullopt, ""))));
}

TEST(OsvIgnoresTest, AFileWithoutEntries) {
  EXPECT_THAT(ParseOsvIgnores(""), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ParseOsvIgnores("# none\n"), IsOkAndHolds(IsEmpty()));
}

TEST(OsvIgnoresTest, ALineItDoesNotKnowIsAnError) {
  for (std::string_view line : {
           "id = 'CVE-1'",                   // the other kind of string
           R"(reason = "a \" quote")",       // an escape
           R"(id = "CVE-1)",                 // no end
           R"(ignoreUntil = "2027-01-06")",  // a string
           "ignoreUntil = 2027-13-06",       // no such month
           "ignoreUntil = 2027-02-30",       // no such day
           "ignoreUntil = 2027-01-06T00:00:00Z",
           R"(other = "x")",  // no such key
           "[[PackageOverrides]]",
       }) {
    EXPECT_THAT(ParseOsvIgnores(absl::StrCat("[[IgnoredVulns]]\n", line)),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("line 2 is not one this reads: ")))
        << line;
  }
}

TEST(OsvIgnoresTest, AKeySetTwiceIsAnError) {
  for (std::string_view line :
       {R"(id = "A")", "ignoreUntil = 2027-03-01", R"(reason = "r")"}) {
    EXPECT_THAT(
        ParseOsvIgnores(absl::StrCat("[[IgnoredVulns]]\n", line, "\n", line)),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("line 3 is not one this reads: ")))
        << line;
  }
}

TEST(OsvIgnoresTest, AKeyOutsideAnEntryIsAnError) {
  EXPECT_THAT(
      ParseOsvIgnores("id = \"CVE-1\"\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("line 1 is not")));
}

}  // namespace
}  // namespace dcfs
