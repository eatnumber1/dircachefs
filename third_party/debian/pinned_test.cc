// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// pinned.json, from which the build makes its Debian packages (pinned.bzl), is
// what the resolver recorded in MODULE.bazel.lock for the package sets of
// MODULE.bazel. The test's data has the resolver's repositories, so Bazel
// refuses to run it while MODULE.bazel.lock is older than MODULE.bazel.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "third_party/debian/debs_lock.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

TEST(PinnedTest, ThePinnedPackagesAreTheResolvedOnes) {
  ASSERT_OK_AND_ASSIGN(std::string module_lock,
                       ScriptReadFile(ScriptPathFromEnv("MODULE_LOCK")));
  ASSERT_OK_AND_ASSIGN(std::string resolved, PinnedPackages(module_lock));
  ASSERT_OK_AND_ASSIGN(std::string pinned,
                       ScriptReadFile(ScriptPathFromEnv("PINNED")));
  // Not EXPECT_EQ, whose message would hold both texts.
  EXPECT_TRUE(resolved == pinned)
      << "pinned.json is not what MODULE.bazel.lock has; fix: bazel run "
         "//third_party/debian:lock_debs -- \"$PWD\"/MODULE.bazel.lock > "
         "third_party/debian/pinned.json; see third_party/debian/README.md";
}

}  // namespace
}  // namespace dcfs
