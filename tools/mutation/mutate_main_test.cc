// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program itself, $MUTATE. What its commands do is in the tests of
// mutate_commands.
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/test_mutants.h"
#include "tools/mutation/test_repository.h"
#include "tools/process_runner.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;

TEST(MutateMainTest, WantsACommand) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       RunScript(ScriptPathFromEnv("MUTATE"), {}));
  EXPECT_EQ(outcome.exit_code, kMutateError);
  EXPECT_THAT(outcome.output, HasSubstr("mutate: INVALID_ARGUMENT: needs a"));
}

TEST(MutateMainTest, RefusesACommandThatItDoesNotKnow) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       RunScript(ScriptPathFromEnv("MUTATE"), {"nonesuch"}));
  EXPECT_EQ(outcome.exit_code, kMutateError);
  EXPECT_THAT(outcome.output, HasSubstr("nonesuch"));
}

TEST(MutateMainTest, TheHelpNamesTheCommandsAndTheFlags) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       RunScript(ScriptPathFromEnv("MUTATE"), {"--help"}));
  EXPECT_THAT(outcome.output, AllOf(HasSubstr("generate --out=MUTANTS.json"),
                                    HasSubstr("--fail_on_survivor")));
}

// Its paths are those of the directory where `bazel run` was called, and
// true(1) is the python3 that runs the gate, so each test passes.
TEST(MutateMainTest, RunsMutantsInACopyOfTheWorkspace) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("workspace"));
  ASSERT_THAT(repository.Commit({{"dcfs/a.cc", "a"}}), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("caller"));
  std::vector<PlannedMutant> mutants = {
      TestMutant({.line = 0, .before = "a", .after = "b"})};
  ASSERT_THAT(WriteStringToFile(absl::StrCat(directory, "/mutants.json"),
                                MutantsJson(mutants)),
              IsOk());
  std::string path = ScriptEnv("PATH");
  ASSERT_OK_AND_ASSIGN(std::string true_program, ResolveProgram("true", path));
  ASSERT_THAT(
      syscalls::symlink(true_program, absl::StrCat(directory, "/python3")),
      IsOk());
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", repository.path()},
      {"BUILD_WORKING_DIRECTORY", directory},
      {"PATH", absl::StrCat(directory, ":", path)},
      {"TMPDIR", directory}};
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome outcome,
      RunScript(ScriptPathFromEnv("MUTATE"),
                {"run", "--mutants=mutants.json", "--killers=//a:b",
                 "--bazelrc=ci.bazelrc", "--gate=/gate",
                 absl::StrCat("--result=", directory, "/results.json")},
                {.environment = environment}));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("SURVIVOR dcfs/a.cc:0"));
  ASSERT_OK_AND_ASSIGN(std::string results, ReadFileToString(absl::StrCat(
                                                directory, "/results.json")));
  EXPECT_THAT(results, HasSubstr("survived"));
}

}  // namespace
}  // namespace dcfs
