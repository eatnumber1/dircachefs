// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test fixture built from the pinned tree ($TESTFIXTURE) runs SQLite's own
// test files, on the host in a scratch directory: it needs neither root nor a
// kernel.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::FieldsAre;

// Runs the fixture on the Tcl script at `path` in `directory`.
absl::StatusOr<ScriptOutcome> RunFixture(const std::string &path,
                                         std::string_view directory) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"TCL_LIBRARY", std::string(absl::StripSuffix(
                          ScriptPathFromEnv("TCL_INIT"), "/init.tcl"))}};
  return RunScript(ScriptPathFromEnv("TESTFIXTURE"), {path},
                   {.directory = directory, .environment = environment});
}

TEST(TestfixtureTest, HasThePinnedVersion) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("version"));
  std::string script = absl::StrCat(directory, "/version.tcl");
  ASSERT_THAT(ScriptWriteFile(script,
                              "sqlite3 db :memory:\n"
                              "puts [db eval {select sqlite_version()}]\n"),
              IsOk());
  EXPECT_THAT(RunFixture(script, directory),
              IsOkAndHolds(FieldsAre(0, "3.53.4\n")));
}

TEST(TestfixtureTest, RunsARealTestFileWithoutAnError) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("select1"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunFixture(ScriptPathFromEnv("SELECT1"), directory));
  int errors = -1;
  int tests = 0;
  // A run that printed no summary, or ran no test, says nothing.
  ASSERT_TRUE(RE2::PartialMatch(
      run.output, R"((?m)^(\d+) errors out of (\d+) tests)", &errors, &tests))
      << run.output;
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_EQ(errors, 0) << run.output;
  constexpr int kFewestTests = 100;
  EXPECT_GT(tests, kFewestTests);
}

}  // namespace
}  // namespace dcfs
