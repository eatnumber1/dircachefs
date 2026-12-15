// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The need_fragment command (need_fragment_main.cc): its --check path, which a
// kernel's own check runs, and its exit statuses.
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace {

using ::dcfs::script_test::Outcome;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kTable =
    "baseline | CONFIG_A=y CONFIG_B=y | the base\n"
    "need_c | CONFIG_C=y | a need\n";

// The command's exit status and output (standard error: standard output is
// empty with --check) for the table in a new directory and a .config.
class CliTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, dcfs::script_test::NewDirectory("cli"));
    table_ = absl::StrCat(directory_, "/table.txt");
    config_ = absl::StrCat(directory_, "/.config");
    ASSERT_THAT(dcfs::script_test::WriteFile(table_, kTable),
                ::absl_testing::IsOk());
  }

  Outcome Run(std::string_view needs, std::string_view config) {
    EXPECT_THAT(dcfs::script_test::WriteFile(config_, config),
                ::absl_testing::IsOk());
    std::vector<std::string> args = {absl::StrCat("--table=", table_),
                                     absl::StrCat("--provides=", needs),
                                     absl::StrCat("--check=", config_)};
    absl::StatusOr<Outcome> outcome = dcfs::script_test::RunScript(
        dcfs::script_test::PathFromEnv("NEED_FRAGMENT"), args);
    EXPECT_THAT(outcome, ::absl_testing::IsOk());
    return outcome.ok() ? *outcome : Outcome{.exit_code = -1};
  }

  std::string directory_;
  std::string table_;
  std::string config_;
};

TEST_F(CliTest, ACompleteConfigExitsZeroAndSaysNothing) {
  Outcome outcome = Run("need_c", "CONFIG_A=y\nCONFIG_B=y\nCONFIG_C=y\n");
  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_THAT(outcome.output, IsEmpty());
}

TEST_F(CliTest, AConfigMissingAnOptionExitsOneNamingJustThatOption) {
  Outcome outcome = Run("need_c", "CONFIG_A=y\nCONFIG_C=y\n");
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("CONFIG_B: wanted =y"));
  EXPECT_EQ(absl::c_count(outcome.output, '\n'), 1);
}

TEST_F(CliTest, AnUnknownNeedExitsTwoNamingIt) {
  Outcome outcome = Run("need_nope", "CONFIG_A=y\n");
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_THAT(outcome.output, HasSubstr("need_nope"));
}

}  // namespace
