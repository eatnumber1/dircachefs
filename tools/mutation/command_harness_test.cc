// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/command_harness.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/fake_program_host.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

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

// bin/clang is a link to a launcher, which starts the program that it is
// called.
TEST(ProgramOfEnvTest, KeepsTheNameOfALink) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("links"));
  ASSERT_THAT(ScriptWriteFile(directory + "/launcher", ""), IsOk());
  ASSERT_THAT(syscalls::symlink("launcher", directory + "/clang"), IsOk());
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread
  ASSERT_EQ(::setenv("LINKED", (directory + "/clang").c_str(), 1), 0);
  EXPECT_THAT(ProgramOfEnv("LINKED", "/clang"),
              IsOkAndHolds(AllOf(StartsWith("/"), EndsWith("/clang"))));
}

TEST(ProgramOfEnvTest, ADirectoryThatIsNotThereIsAnError) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread
  ASSERT_EQ(::setenv("GONE", "gone/bin/clang", 1), 0);
  EXPECT_THAT(ProgramOfEnv("GONE", "/clang"),
              StatusIs(absl::StatusCode::kNotFound));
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
