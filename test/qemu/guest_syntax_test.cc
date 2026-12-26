// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every shell script the guests run parses under the guest's own shell, the
// pinned busybox ash (`sh -n`), which runs on the host as it is static. A
// parse error stops a guest script at that line without a word, and nothing
// after it runs.
// Environment: BUSYBOX, and GUEST_SCRIPTS, the scripts separated by spaces.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

absl::StatusOr<ScriptOutcome> Parse(const std::string &script) {
  return RunScript(ScriptPathFromEnv("BUSYBOX"), {"sh", "-n", script});
}

TEST(GuestSyntax, EveryGuestScriptParses) {
  std::vector<std::string> scripts =
      absl::StrSplit(ScriptEnv("GUEST_SCRIPTS"), ' ', absl::SkipEmpty());
  ASSERT_FALSE(scripts.empty());
  for (const std::string &script : scripts) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Parse(script));
    EXPECT_EQ(outcome.exit_code, 0) << script << ": " << outcome.output;
  }
}

TEST(GuestSyntax, AScriptThatDoesNotParseIsFound) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("syntax"));
  std::string script = directory + "/broken.sh";
  ASSERT_THAT(ScriptWriteFile(script, "if true; then\n  echo a\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Parse(script));
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
}

}  // namespace
}  // namespace dcfs
