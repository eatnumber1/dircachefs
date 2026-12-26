// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program tidy_config_maker. What the configuration holds is
// query_files_test's.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::Eq;
using ::testing::HasSubstr;

class TidyConfigMakerTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        std::string directory,
        ScriptNewDirectory(
            testing::UnitTest::GetInstance()->current_test_info()->name()));
    tidy_ = absl::StrCat(directory, "/clang-tidy");
    names_ = absl::StrCat(directory, "/names.txt");
    query_ = absl::StrCat(directory, "/banned_std.query");
    ASSERT_THAT(ScriptWriteFile(tidy_, "Checks: >\n  -*,\n  misc-*\n"), IsOk());
    ASSERT_THAT(ScriptWriteFile(names_, "open\n"), IsOk());
    ASSERT_THAT(ScriptWriteFile(query_, "match x().bind(\"banned_std\")\n"),
                IsOk());
  }

  static absl::StatusOr<ScriptOutcome> Run(
      const std::vector<std::string> &args) {
    return RunScript(ScriptPathFromEnv("TIDY_CONFIG_MAKER"), args);
  }

  std::string tidy_;
  std::string names_;
  std::string query_;
};

TEST_F(TidyConfigMakerTest, PrintsTheConfiguration) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({tidy_, names_, query_}));
  EXPECT_THAT(run.exit_code, Eq(0));
  EXPECT_THAT(run.output, AllOf(HasSubstr("  - Name: banned-std\n"),
                                HasSubstr("hasAnyName(\"open\")")));
}

TEST_F(TidyConfigMakerTest, WithoutAMatcherItSaysHowToRunIt) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({tidy_, names_}));
  EXPECT_THAT(run.exit_code, Eq(1));
  EXPECT_THAT(run.output, HasSubstr("usage: tidy_config_maker"));
}

TEST_F(TidyConfigMakerTest, AFileThatIsNotThereIsAnError) {
  constexpr std::string_view kAbsent = "/no/such/file";
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{std::string(kAbsent), names_, query_},
        std::vector<std::string>{tidy_, std::string(kAbsent), query_},
        std::vector<std::string>{tidy_, names_, std::string(kAbsent)}}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(args));
    EXPECT_THAT(run.exit_code, Eq(1));
    EXPECT_THAT(run.output, HasSubstr("tidy_config_maker: NOT_FOUND"));
  }
}

TEST_F(TidyConfigMakerTest, AMatcherThatIsNoCheckIsRefused) {
  ASSERT_THAT(ScriptWriteFile(query_, "let a b()\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({tidy_, names_, query_}));
  EXPECT_THAT(run.exit_code, Eq(1));
  EXPECT_THAT(run.output, HasSubstr("banned_std.query has no `match`"));
}

}  // namespace
}  // namespace dcfs
