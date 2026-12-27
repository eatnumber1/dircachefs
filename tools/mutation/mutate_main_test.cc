// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program itself, $MUTATE. What its commands do is in the tests of
// mutate_commands.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/test_mutants.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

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

struct MutantRun {
  ScriptOutcome outcome;
  // The file of --result.
  std::string results;
};

// Runs one mutant of a new repository under the test's directory `name`. The
// paths are those of the directory where `bazel run` was called, and true(1) is
// the Bazel, so each test passes. The disk is that of the machine.
absl::StatusOr<MutantRun> RunOneMutant(std::string_view name,
                                       int disk_floor_gib) {
  ASSIGN_OR_RETURN(TestRepository repository,
                   TestRepository::Create(absl::StrCat(name, "/workspace")));
  RETURN_IF_ERROR(repository.Commit({{"dcfs/a.cc", "a"}}).status());
  ASSIGN_OR_RETURN(std::string directory,
                   ScriptNewDirectory(absl::StrCat(name, "/caller")));
  std::vector<PlannedMutant> mutants = {
      TestMutant({.line = 0, .before = "a", .after = "b"})};
  RETURN_IF_ERROR(WriteStringToFile(absl::StrCat(directory, "/mutants.json"),
                                    MutantsJson(mutants)));
  std::string path = ScriptEnv("PATH");
  ASSIGN_OR_RETURN(std::string true_program, ResolveProgram("true", path));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", repository.path()},
      {"BUILD_WORKING_DIRECTORY", directory},
      {"PATH", path},
      {"TMPDIR", directory}};
  ASSIGN_OR_RETURN(
      ScriptOutcome outcome,
      RunScript(ScriptPathFromEnv("MUTATE"),
                {"run", "--mutants=mutants.json", "--killers=//a:b",
                 "--bazelrc=ci.bazelrc", absl::StrCat("--bazel=", true_program),
                 absl::StrCat("--disk_floor_gib=", disk_floor_gib),
                 absl::StrCat("--result=", directory, "/results.json")},
                {.environment = environment}));
  ASSIGN_OR_RETURN(std::string results,
                   ReadFileToString(absl::StrCat(directory, "/results.json")));
  return MutantRun{.outcome = std::move(outcome),
                   .results = std::move(results)};
}

TEST(MutateMainTest, RunsMutantsInACopyOfTheWorkspace) {
  ASSERT_OK_AND_ASSIGN(MutantRun run, RunOneMutant("run", 0));
  EXPECT_EQ(run.outcome.exit_code, 0) << run.outcome.output;
  EXPECT_THAT(run.outcome.output, HasSubstr("SURVIVOR dcfs/a.cc:0"));
  EXPECT_THAT(run.results, HasSubstr("survived"));
}

TEST(MutateMainTest, RunsNoMutantOnADiskWithLessFreeThanTheFloor) {
  // More than any disk has: 2^30 GiB.
  constexpr int kFloorGib = 1 << 30;
  ASSERT_OK_AND_ASSIGN(MutantRun run, RunOneMutant("floor", kFloorGib));
  EXPECT_EQ(run.outcome.exit_code, 2) << run.outcome.output;
  EXPECT_THAT(run.outcome.output,
              HasSubstr("less than 1073741824 GiB of disk free: 1 mutants"));
  EXPECT_THAT(run.results, Not(HasSubstr("survived")));
}

}  // namespace
}  // namespace dcfs
