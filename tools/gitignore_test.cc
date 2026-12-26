// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The .gitignore of the tree ($GITIGNORE) ignores a lane's private .review/,
// where every worker's TMPDIR is (rule worker-readable-scratch), so a fresh
// clone needs nothing else. A clone's own .git/info/exclude and a user's global
// one may match it too, so git runs in a new repository with both empty, and a
// first test shows that it ignores nothing without the file.
#include <string>
#include <utility>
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
using ::absl_testing::IsOkAndHolds;
using ::testing::_;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Not;

class GitignoreTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(home_, ScriptNewDirectory("home"));
    ASSERT_OK_AND_ASSIGN(repository_, ScriptNewDirectory("repository"));
    ASSERT_THAT(Git({"init", "-q"}), IsOkAndHolds(FieldsAre(0, _)));
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(repository_, "/.git/info/exclude"), ""),
        IsOk());
    ASSERT_THAT(ScriptWriteFile(
                    absl::StrCat(repository_, "/.review/tmp/scratch.txt"), "x"),
                IsOk());
  }

  // Runs git in the repository. It reads no configuration of the user or the
  // system: with GIT_CONFIG_GLOBAL and GIT_CONFIG_SYSTEM set, git reads neither
  // of those files (git(1)).
  absl::StatusOr<ScriptOutcome> Git(std::vector<std::string> arguments) const {
    arguments.insert(arguments.begin(), {"git", "-C", repository_});
    std::vector<std::pair<std::string, std::string>> environment = {
        {"HOME", home_},
        {"XDG_CONFIG_HOME", home_},
        {"GIT_CONFIG_GLOBAL", "/dev/null"},
        {"GIT_CONFIG_SYSTEM", "/dev/null"},
        // No maintenance in the background: it could outlive the test.
        {"GIT_CONFIG_COUNT", "2"},
        {"GIT_CONFIG_KEY_0", "maintenance.auto"},
        {"GIT_CONFIG_VALUE_0", "false"},
        {"GIT_CONFIG_KEY_1", "gc.auto"},
        {"GIT_CONFIG_VALUE_1", "0"},
    };
    return RunScript("/usr/bin/env", arguments, {.environment = environment});
  }

  // `git check-ignore -q` prints nothing; its exit code is 0 when the path is
  // ignored, 1 when it is not and 128 when git failed (git-check-ignore(1)).
  absl::StatusOr<ScriptOutcome> CheckIgnore() const {
    return Git({"check-ignore", "-q", ".review/tmp/scratch.txt"});
  }

  std::string home_;
  std::string repository_;
};

TEST_F(GitignoreTest, TheRepositoryRunsNoBackgroundWork) {
  EXPECT_THAT(Git({"config", "--get", "maintenance.auto"}),
              IsOkAndHolds(FieldsAre(0, "false\n")));
  EXPECT_THAT(Git({"config", "--get", "gc.auto"}),
              IsOkAndHolds(FieldsAre(0, "0\n")));
}

TEST_F(GitignoreTest, NothingElseIgnoresReview) {
  EXPECT_THAT(CheckIgnore(), IsOkAndHolds(FieldsAre(1, _)));
}

TEST_F(GitignoreTest, TheFileOfTheTreeIgnoresReview) {
  ASSERT_OK_AND_ASSIGN(std::string gitignore,
                       ScriptReadFile(ScriptPathFromEnv("GITIGNORE")));
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(repository_, "/.gitignore"), gitignore),
      IsOk());
  EXPECT_THAT(CheckIgnore(), IsOkAndHolds(FieldsAre(0, _)));
  EXPECT_THAT(Git({"status", "--porcelain", "--untracked-files=all"}),
              IsOkAndHolds(FieldsAre(0, Not(HasSubstr(".review")))));
}

}  // namespace
}  // namespace dcfs
