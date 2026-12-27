// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The "sleep 1" of pjdfstest's tests, as the patched tests/misc.sh runs it
// (third_party/pjdfstest/0002-sleep-margin.patch): it waits longer than the
// whole second the tests name, so that two changes it separates are stamped in
// different seconds whatever the lag of the kernel's coarse clock.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// chosen: where the host's sh is; the test names no other program.
constexpr char kPath[] = "/usr/bin:/bin";

// The path of tests/misc.sh among the files of the pjdfstest tests.
std::string MiscSh() {
  for (std::string_view file :
       absl::StrSplit(RequiredVariable("TESTS_FILES"), ' ')) {
    if (absl::EndsWith(file, "/tests/misc.sh")) return std::string(file);
  }
  ADD_FAILURE() << "tests/misc.sh is not among the data";
  return "";
}

// The argument `sleep 1` passes to the program that sleeps, found by running
// the sleep() of misc.sh with `command` replaced by a function that prints
// what it was given instead of running it.
double ArgumentOfSleepOneSecond() {
  std::string script =
      absl::StrCat("eval \"$(sed -n '/^sleep()/,/^}/p' ", MiscSh(),
                   ")\"\n"
                   "command() { shift; echo \"$@\"; }\n"
                   "sleep 1\n");
  ProcessRunner runner(kPath);
  std::vector<std::string> argv = {"sh", "-c", script};
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  EXPECT_THAT(result, IsOk());
  EXPECT_EQ(result->exit_code, 0) << result->output;
  double seconds = 0;
  EXPECT_TRUE(
      absl::SimpleAtod(absl::StripAsciiWhitespace(result->output), &seconds))
      << result->output;
  return seconds;
}

TEST(PjdfstestSleepTest, SleepOneSecondWaitsLongerThanOneSecond) {
  EXPECT_GT(ArgumentOfSleepOneSecond(), 1.0);
}

}  // namespace
}  // namespace dcfs
