// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks that read every file of the repository over the checkout
// that MODULE_BAZEL, a link in the runfiles, leads to.
#include <string>

#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/checks.h"
#include "tools/repo_shape/git_files.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

TEST(RepoShape, EveryCheckOfEveryFileHolds) {
  ASSERT_OK_AND_ASSIGN(std::string module,
                       syscalls::realpath(RequiredVariable("MODULE_BAZEL")));
  ASSERT_OK_AND_ASSIGN(SourceTree tree,
                       ReadCheckout(module.substr(0, module.rfind('/'))));
  ASSERT_TRUE(tree.IsFile("MODULE.bazel"));
  for (const CheckResult &check : EveryFileChecks(tree)) {
    EXPECT_EQ(Report(check.refusals), "") << check.name;
  }
}

}  // namespace
}  // namespace dcfs
