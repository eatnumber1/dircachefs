// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs $REPO_SHAPE, with the environment that `bazel run` gives it, over the
// checkout that MODULE_BAZEL, a link in the runfiles, leads to. No other test
// runs the checks that read every file over the repository.
#include <string>
#include <utility>
#include <vector>

#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

TEST(RepoShape, TheProgramFindsNothingInTheCheckout) {
  ASSERT_OK_AND_ASSIGN(std::string module,
                       syscalls::realpath(RequiredVariable("MODULE_BAZEL")));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", module.substr(0, module.rfind('/'))},
      {"SHARED_RULES", RequiredVariable("SHARED_RULES")}};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       RunScript(ScriptPathFromEnv("REPO_SHAPE"), {},
                                 {.environment = environment}));
  EXPECT_EQ(outcome.output, "");
  EXPECT_EQ(outcome.exit_code, 0);
}

}  // namespace
}  // namespace dcfs
