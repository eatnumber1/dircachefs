// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_cpu_stat.h"

#include <optional>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cost {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Optional;

TEST(CostCpuStatTest, ParsesTheThreeCounters) {
  EXPECT_THAT(
      ParseCpuStat("usage_usec 300\nuser_usec 200\n"
                   "system_usec 100\nnr_periods 0\n"),
      IsOkAndHolds(AllOf(Field(&CpuStat::usage_usec, 300u),
                         Field(&CpuStat::user_usec, Optional(200u)),
                         Field(&CpuStat::system_usec, Optional(100u)))));
}

TEST(CostCpuStatTest, TheSplitMayBeAbsent) {
  EXPECT_THAT(ParseCpuStat("usage_usec 300\n"),
              IsOkAndHolds(AllOf(Field(&CpuStat::usage_usec, 300u),
                                 Field(&CpuStat::user_usec, std::nullopt),
                                 Field(&CpuStat::system_usec, std::nullopt))));
}

TEST(CostCpuStatTest, WithoutUsageIsAnError) {
  EXPECT_THAT(ParseCpuStat("user_usec 200\nsystem_usec 100\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CostCpuStatTest, AUsageThatIsNoNumberIsAnError) {
  EXPECT_THAT(ParseCpuStat("usage_usec 300\nusage_usec many\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("invalid counter")));
}

TEST(CostCpuStatTest, ASystemHalfThatIsNoNumberIsAbsentAndNoError) {
  absl::StatusOr<CpuStat> stat =
      ParseCpuStat("usage_usec 300\nuser_usec 200\nsystem_usec many\n");
  ASSERT_TRUE(stat.ok()) << stat.status();
  EXPECT_FALSE(stat->system_usec.has_value());
  EXPECT_EQ(CostCpuLine(*stat), "");
}

// The usage is what the COST line needs; the split is only reported.
TEST(CostCpuStatTest, ASplitThatIsNoNumberIsAbsentAndNoError) {
  absl::StatusOr<CpuStat> stat =
      ParseCpuStat("usage_usec 300\nuser_usec many\nsystem_usec 100\n");
  ASSERT_TRUE(stat.ok()) << stat.status();
  EXPECT_EQ(stat->usage_usec, 300u);
  EXPECT_FALSE(stat->user_usec.has_value());
  EXPECT_EQ(CostCpuLine(*stat), "");
}

TEST(CostCpuStatTest, TheLineNamesUserAndSystem) {
  EXPECT_EQ(CostCpuLine(CpuStat{
                .usage_usec = 300, .user_usec = 200, .system_usec = 100}),
            "COST-CPU user_us=200 system_us=100");
}

TEST(CostCpuStatTest, NoLineWhereTheSplitIsUnknown) {
  EXPECT_EQ(CostCpuLine(CpuStat{.usage_usec = 300, .user_usec = 200}), "");
  EXPECT_EQ(CostCpuLine(CpuStat{.usage_usec = 300}), "");
}

}  // namespace
}  // namespace dcfs::cost
