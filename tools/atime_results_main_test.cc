// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command's exit contract (tools/atime_survey_main.cc): a relative path,
// an unreadable log or a log holding no run produces no file, exit 2; a
// survey's log is the file on standard output.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"
#include "tools/test_first.h"

namespace dcfs::atime_survey {
namespace {

using ::absl_testing::IsOk;
using test_first::CommandResult;
using test_first::ProcessRunner;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

constexpr char kTool[] = "/test/data/atime_results_static";
constexpr char kLog[] = "/tmp/atime-results-log";
constexpr char kMissing[] = "/tmp/atime-results-missing";
// chosen: the usual file mode, rw-r--r--.
constexpr mode_t kFileMode = 0644;

// One run of a survey as Bazel prints it with --test_output=all.
constexpr std::string_view kSurveyLog =
    "==================== Test output for //formal:atime_x_test:\n"
    "<<\"violated\", \"CrashSafe\">>\n"
    "<<\"max\", \"spins\", 2>>\n"
    "Model checking completed. No error has been found.\n"
    "10 states generated, 5 distinct states found, 0 states left on queue.\n"
    "================================================\n";

absl::Status WriteFile(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   backing::Openat(DirFd::Cwd(), path,
                                   O_CREAT | O_TRUNC | O_WRONLY, kFileMode));
  return backing::Write(fd, text.data(), text.size()).status();
}

absl::StatusOr<CommandResult> Tool(const std::vector<std::string> &paths) {
  std::vector<std::string> argv = {kTool};
  argv.insert(argv.end(), paths.begin(), paths.end());
  ProcessRunner runner("/bin");
  return runner.Run(argv);
}

TEST(AtimeResultsMainTest, ARelativePathIsNoFileExitTwo) {
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({"LOG"}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, HasSubstr("LOG: not an absolute path"));
  EXPECT_THAT(result.output, Not(HasSubstr("ATIME_RESULTS")));
}

TEST(AtimeResultsMainTest, AMissingLogIsNoFileExitTwo) {
  syscalls::unlink(kMissing).IgnoreError();
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({kMissing}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, StartsWith("atime_results: "));
  EXPECT_THAT(result.output, HasSubstr(kMissing));
  EXPECT_THAT(result.output, Not(HasSubstr("ATIME_RESULTS")));
}

TEST(AtimeResultsMainTest, ALogWithNoRunIsNoFileExitTwo) {
  ASSERT_THAT(WriteFile(kLog, "INFO: Build completed successfully\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({kLog}));
  EXPECT_EQ(result.exit_code, 2) << result.output;
  EXPECT_THAT(result.output, StartsWith("atime_results: "));
  EXPECT_THAT(result.output, Not(HasSubstr("ATIME_RESULTS")));
}

TEST(AtimeResultsMainTest, ASurveysLogPrintsTheFileExitZero) {
  ASSERT_THAT(WriteFile(kLog, kSurveyLog), IsOk());
  ASSERT_OK_AND_ASSIGN(CommandResult result, Tool({kLog}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, StartsWith("# SPDX-License-Identifier: "
                                        "PolyForm-Noncommercial-1.0.0\n"));
  EXPECT_THAT(result.output,
              EndsWith("ATIME_RESULTS = {\n"
                       "    \"atime_x\": ([\"CrashSafe\"], (0, 2, 0, 0), "
                       "(10, 5), []),\n"
                       "}\n"));
}

}  // namespace
}  // namespace dcfs::atime_survey
