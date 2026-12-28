// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs --help and --version under the installed name `dcfs`, and mount.dcfs -V.
// The comments name the checks of the shell script this replaced.
#include <sys/wait.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::testing::ContainsRegex;
using ::testing::HasSubstr;

// The dcfs binary run as `name` with `arguments`: its end, and its standard
// output and error.
absl::StatusOr<ProgramRun> RunAs(
    std::string_view name, std::initializer_list<std::string_view> arguments) {
  std::vector<std::string> argv = {std::string(name)};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  return RunProgram(kDcfsBinary, argv, Capture::kOutput);
}

// help-shows-usage. dcfs has no flags of its own (the options are the
// wrapper's and Abseil's logging flags, README "Usage"), so --help says how
// dcfs is started. Abseil exits 1 after --help whatever happens, so the status
// is not checked.
TEST(HelpTest, HelpSaysHowDcfsIsStarted) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunAs("dcfs", {"--help"}));
  EXPECT_THAT(run.output, HasSubstr("started by mount(8) as mount.dcfs"));
}

// version-exit-status, version-line.
TEST(HelpTest, VersionPrintsTheVersion) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunAs("dcfs", {"--version"}));
  EXPECT_EQ(run.wait_status, W_EXITCODE(0, 0)) << run.output;
  EXPECT_THAT(run.output, ContainsRegex("(^|\n)dcfs [0-9A-Za-z]"));
}

// mount-helper-version: -V is the mount-helper convention.
TEST(HelpTest, TheMountHelperPrintsTheVersion) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunAs("mount.dcfs", {"-V"}));
  EXPECT_EQ(run.wait_status, W_EXITCODE(0, 0)) << run.output;
  EXPECT_THAT(run.output,
              ContainsRegex("(^|\n)mount.dcfs \\(dcfs [0-9A-Za-z]"));
}

// plain-dcfs-points-to-wrapper: the plain command line is gone (decision 8).
TEST(HelpTest, APlainCommandLineIsSentToTheMountHelper) {
  ASSERT_OK_AND_ASSIGN(ProgramRun run, RunAs("dcfs", {TestTmp(), "/mnt"}));
  EXPECT_NE(run.wait_status, W_EXITCODE(0, 0));
  EXPECT_THAT(run.output, HasSubstr("mount.dcfs"));
}

}  // namespace
}  // namespace dcfs
