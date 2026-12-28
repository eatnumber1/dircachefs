// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reproducer of a kernel bug parses under the guest's shell, the pinned
// busybox ash (`sh -n`), and looks for the btrfs warning by words that each
// form of the kernel's line has.
// Environment: BUSYBOX, REPRODUCER (the script) and SEARCHES, how many of its
// lines look for the warning.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::SizeIs;

absl::StatusOr<ScriptOutcome> Parse(const std::string &script) {
  return RunScript(ScriptPathFromEnv("BUSYBOX"), {"sh", "-n", script});
}

TEST(ReproducerTest, TheScriptParses) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       Parse(ScriptPathFromEnv("REPRODUCER")));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
}

TEST(ReproducerTest, AScriptThatDoesNotParseIsFound) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("syntax"));
  std::string script = directory + "/broken.sh";
  ASSERT_THAT(ScriptWriteFile(script, "if true; then\n  echo a\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Parse(script));
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
}

// "A WARNING that names btrfs_destroy_inode" is in both forms: up to Linux 6.18
// the line has the function after the file, later after "at"
// (@bedrock//test/qemu:kernel_failure_patterns_test).
TEST(ReproducerTest, TheBtrfsWarningIsSoughtInBothItsForms) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ScriptReadFile(ScriptPathFromEnv("REPRODUCER")));
  std::vector<std::string_view> searches;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (!absl::StrContains(line, "btrfs_destroy_inode")) continue;
    // Not the comments or the echoes.
    if (absl::StrContains(line, "grep") ||
        absl::StripLeadingAsciiWhitespace(line).starts_with('/')) {
      searches.push_back(line);
    }
  }
  int expected = 0;
  ASSERT_TRUE(absl::SimpleAtoi(ScriptEnv("SEARCHES"), &expected));
  EXPECT_THAT(searches, SizeIs(expected));
  EXPECT_THAT(searches, Each(HasSubstr("WARNING: .*btrfs_destroy_inode")));
}

}  // namespace
}  // namespace dcfs
