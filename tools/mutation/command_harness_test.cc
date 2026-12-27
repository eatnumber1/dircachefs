// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/command_harness.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/fake_program_host.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(FakeProgramHostTest, RefusesAProgramThatIsNotFaked) {
  FakeProgramHost host;
  EXPECT_THAT(
      host.Run({.argv = {"bazel", "test"}, .directory = "/"}),
      StatusIs(absl::StatusCode::kPermissionDenied, HasSubstr("bazel test")));
}

TEST(ProgramOfEnvTest, NamesWhatIsNotInTheList) {
  EXPECT_THAT(ProgramOfEnv("NONESUCH", "/bin/clang"),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("$NONESUCH")));
}

TEST(CommandHarnessTest, NeedsADirectoryForItselfAndForItsRepository) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("taken"));
  ASSERT_THAT(ScriptWriteFile(directory + "/file", ""), IsOk());
  EXPECT_THAT(CommandHarness::Create("taken/file/x", {}), Not(IsOk()));
  EXPECT_THAT(TestRepository::Create("taken/file/x"), Not(IsOk()));
}

TEST(TestRepositoryTest, ACommitOfNothingIsAnError) {
  ASSERT_OK_AND_ASSIGN(TestRepository repository,
                       TestRepository::Create("nothing"));
  EXPECT_THAT(repository.Commit({}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("git exited 1")));
}

}  // namespace
}  // namespace dcfs
