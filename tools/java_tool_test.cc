// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests of the program a tla_java_tool is (tools/java_tool_main.cc), with a
// `java` that says how it was started (tools/testonly/fake_java_main.cc).
#include "tools/java_tool.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr std::string_view kOptions =
    "java=jdk/java\ntool_jar=t.jar\ntla_jar=../tla.jar\nmain_class=Main\n";

TEST(JavaToolArgvTest, RefusesOptionsItCannotUse) {
  EXPECT_THAT(JavaToolArgv("java=jdk/java\n", "/r", "/tmp", {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("missing key: tool_jar")));
  EXPECT_THAT(
      JavaToolArgv(absl::StrCat(kOptions, "java=other\n"), "/r", "/tmp", {}),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("repeated key: java")));
}

TEST(JavaToolArgvTest, StartsTheClassWithBothJars) {
  std::vector<std::string> args = {"MC", "two words"};
  EXPECT_THAT(JavaToolArgv(kOptions, "/r", "/own", args),
              absl_testing::IsOkAndHolds(testing::ElementsAre(
                  "/r/jdk/java", "-XX:+UseSerialGC", "-XX:TieredStopAtLevel=1",
                  "-Xss4m", "-Djava.io.tmpdir=/own", "-cp",
                  "/r/t.jar:/r/../tla.jar", "Main", "MC", "two words")));
}

using Environment = std::vector<std::pair<std::string, std::string>>;

class JavaToolTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(runfiles_, ScriptNewDirectory("runfiles"));
    ASSERT_THAT(ScriptWriteFile(Path("tool.options"), kOptions), IsOk());
    ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("JAVA_TOOL"), Path("tool")),
                IsOk());
    ASSERT_THAT(syscalls::mkdir(Path("jdk"), 0700), IsOk());
    ASSERT_THAT(
        syscalls::symlink(ScriptPathFromEnv("FAKE_JAVA"), Path("jdk/java")),
        IsOk());
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(runfiles_, "/main/", name);
  }

  // Lays `environment` over the test's own, which names the file of a coverage
  // build's record.
  absl::StatusOr<ScriptOutcome> Run(const Environment &environment) {
    return RunScript(Path("tool"), {"MC", "two words"},
                     {.environment = environment});
  }

  std::string runfiles_;
};

TEST_F(JavaToolTest, RunsTheClassWithItsArgumentsAndKeepsTheStatus) {
  constexpr int kStatus = 7;
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"RUNFILES_DIR", runfiles_},
                            {"TEST_WORKSPACE", "main"},
                            {"TMPDIR", "/own"},
                            {"FAKE_JAVA_STATUS", absl::StrCat(kStatus)}}));
  EXPECT_EQ(run.exit_code, kStatus);
  EXPECT_THAT(
      run.output,
      StartsWith(absl::StrCat(
          "ARGS: -XX:+UseSerialGC -XX:TieredStopAtLevel=1 -Xss4m "
          "-Djava.io.tmpdir=/own -cp ",
          Path("t.jar"), ":", Path("../tla.jar"), " Main MC two words\n")));
}

TEST_F(JavaToolTest, UsesTmpWithoutTmpdir) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run({{"RUNFILES_DIR", runfiles_},
                                               {"TEST_WORKSPACE", "main"},
                                               {"TMPDIR", ""}}));
  EXPECT_THAT(run.output, HasSubstr(" -Djava.io.tmpdir=/tmp "));
}

TEST_F(JavaToolTest, SaysWhyItCannotRun) {
  constexpr int kNotRun = 2;
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       Run({{"RUNFILES_DIR", ""}, {"TEST_WORKSPACE", "main"}}));
  EXPECT_EQ(run.exit_code, kNotRun);
  EXPECT_THAT(run.output,
              HasSubstr("RUNFILES_DIR and TEST_WORKSPACE must be set"));
  Environment environment = {{"RUNFILES_DIR", runfiles_},
                             {"TEST_WORKSPACE", ""}};
  ASSERT_OK_AND_ASSIGN(run, Run(environment));
  EXPECT_EQ(run.exit_code, kNotRun);
  environment.back().second = "main";
  ASSERT_THAT(syscalls::unlink(Path("jdk/java")), IsOk());
  ASSERT_OK_AND_ASSIGN(run, Run(environment));
  EXPECT_EQ(run.exit_code, kNotRun);
  EXPECT_THAT(run.output, HasSubstr("jdk/java"));
  ASSERT_THAT(ScriptWriteFile(Path("tool.options"), "java=j\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(run, Run(environment));
  EXPECT_THAT(run.output, HasSubstr("missing key: tool_jar"));
  ASSERT_THAT(syscalls::unlink(Path("tool.options")), IsOk());
  ASSERT_OK_AND_ASSIGN(run, Run(environment));
  EXPECT_THAT(run.output, HasSubstr("tool.options"));
}

}  // namespace
}  // namespace dcfs
