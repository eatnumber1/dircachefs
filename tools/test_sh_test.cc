// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the test selection of .github/ci/test.sh: the
// xfstests shards (tagged `xfstests`) have a job of their own, so the shards
// of the full, asan and ubsan jobs (no --tag) must not select them, and the
// xfstests job (--tag=xfstests-<fstype>) must select them. The script
// (TEST_SH) prints its cquery expressions with --print-queries, so no Bazel
// runs here.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::script_test {
namespace {

using ::testing::ContainsRegex;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;

// What `test.sh --print-queries ARGS` prints, which must succeed.
std::string Queries(const std::vector<std::string> &args) {
  std::vector<std::string> argv = {"--print-queries"};
  argv.insert(argv.end(), args.begin(), args.end());
  absl::StatusOr<Outcome> run =
      RunScript(PathFromEnv("TEST_SH"), argv, {.capture = Capture::kStdout});
  EXPECT_TRUE(run.ok());
  EXPECT_EQ(run->exit_code, 0);
  return run->output;
}

// The default selection leaves out tests tagged xfstests (and manual), in
// every size it is asked for.
TEST(TestShTest, TheDefaultSelectionLeavesOutXfstestsInEverySize) {
  std::string all = Queries({"--sizes=small,large,enormous"});
  // As the shell counted: the lines of the output without its trailing
  // newlines, so that an extra blank line is a fourth.
  std::string_view text = all;
  while (absl::ConsumeSuffix(&text, "\n")) {
  }
  std::vector<std::string> lines = absl::StrSplit(text, '\n');
  ASSERT_EQ(lines.size(), 3) << "one expression per size expected: " << all;
  for (const std::string &line : lines) {
    EXPECT_THAT(line, EndsWith("except attr(tags, 'manual|xfstests', "
                               "tests(//...))"))
        << "the default selection does not leave out xfstests";
    EXPECT_THAT(line,
                Not(ContainsRegex(
                    "attr\\(tags, 'xfstests.*tests\\(//\\.\\.\\.\\)\\)\\) "
                    "except")))
        << "the default selection selects by tag";
  }
  EXPECT_THAT(all, HasSubstr("attr(size, '^small$'"));
  EXPECT_THAT(all, HasSubstr("attr(size, '^enormous$'"));
}

// --tag selects only that tag, and still leaves out manual tests (the native
// and dev variants of the shards).
TEST(TestShTest, ATagSelectsOnlyThatTagAndLeavesOutManualTests) {
  for (std::string fs : {"ext4", "xfs", "btrfs"}) {
    EXPECT_EQ(Queries({absl::StrCat("--tag=xfstests-", fs), "--sizes=large"}),
              absl::StrCat("attr(size, '^large$', attr(tags, 'xfstests-", fs,
                           "', tests(//...))) except attr(tags, 'manual', "
                           "tests(//...))\n"));
  }
}

// The tag name is matched whole by the shell, not taken as a pattern here: the
// same script with another tag selects that one.
TEST(TestShTest, AnotherTagSelectsThatOne) {
  std::string other = Queries({"--tag=nfs", "--sizes=large"});
  EXPECT_THAT(other, HasSubstr("attr(tags, 'nfs', tests(//...))"));
  EXPECT_THAT(other, Not(HasSubstr("xfstests")));
}

}  // namespace
}  // namespace dcfs::script_test
