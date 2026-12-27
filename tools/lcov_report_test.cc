// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/lcov_report.h"

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kReport =
    "TN:\nSF:dcfs/a.cc\nDA:1,3\nLH:1\nLF:2\nend_of_record\n"
    "SF:dcfs/a_test.cc\nLH:0\nLF:0\nend_of_record\n"
    "SF:third_party/dcfs/b.cc\nLH:1\nLF:1\nend_of_record\n"
    "SF:tools/c.cc\nLH:0\nLF:10\nend_of_record\n";
constexpr std::string_view kCut =
    "TN:\nSF:dcfs/a.cc\nDA:1,3\nLH:1\nLF:2\nend_of_record\n"
    "SF:tools/c.cc\nLH:0\nLF:10\nend_of_record\n";

TEST(LcovReportTest, TheCutKeepsOurFilesThatMeasuredALine) {
  EXPECT_EQ(CutToOurCode(kReport), kCut);
  EXPECT_EQ(CutToOurCode(kCut), kCut);
  EXPECT_EQ(CutToOurCode(""), "");
  for (std::string_view ours : {"SF:bedrock/a.cc\nLF:1\nend_of_record\n",
                                "SF:fusewire/a.cc\nLF:1\nend_of_record\n",
                                "SF:bench/a.cc\nLF:1\nend_of_record\n",
                                "SF:examples/a.cc\nLF:1\nend_of_record\n"}) {
    EXPECT_EQ(CutToOurCode(ours), ours);
  }
}

TEST(LcovReportTest, LinesRunAreThoseOfTheFilesOwnRecord) {
  EXPECT_THAT(LinesRun(kReport, "dcfs/a.cc"), IsOkAndHolds(1));
  EXPECT_THAT(LinesRun(kReport, "tools/c.cc"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("no line of tools/c.cc ran (LH:0)")));
  EXPECT_THAT(LinesRun("SF:a.cc\nLH:many\n", "a.cc"),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  // The name of a file that has a record is the end of this one.
  EXPECT_THAT(LinesRun(kReport, "a.cc"), StatusIs(absl::StatusCode::kNotFound));
  // A record without the count does not take the next one's.
  EXPECT_THAT(LinesRun("SF:a.cc\nend_of_record\nSF:b.cc\nLH:1\n", "a.cc"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(LinesRun("", "a.cc"), StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
