// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cells of guest/fault_recover.sh run a command through dcfs under
// `cell` (guest/lib.sh), which holds it to a limit as a hang guard. A cell
// that never returns must FAIL by name: the helpers that expect an error
// (fails, may_succeed, fill_fails) took the killed command's non-zero status
// for dcfs's error and passed. The guest's own busybox sh and timeout run the
// function; the environment names the files: FAULT_CELL_BUSYBOX,
// FAULT_CELL_LIB and FAULT_CELL_SCRIPT. The same goes for must_fail of
// guest/fault_shutdown.sh (FAULT_SHUTDOWN_SCRIPT): a command that reports an
// error over the crashed backing passes, one that did not run (126, 127) or
// died by a signal (128 and above) or succeeded does not.
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"

namespace {

namespace fs = std::filesystem;

using ::dcfs::testonly::EnvironmentValueOfThisProcess;

// The length of "\n}\n", which ends a shell function in the scripts.
constexpr std::size_t kFunctionEndLength = 3;

class FaultCellTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(EnvironmentValueOfThisProcess("TEST_TMPDIR")) / "guest";
    fs::create_directories(work_);
    for (std::string_view applet : {"sh", "timeout", "sleep", "echo"}) {
      fs::create_symlink(
          fs::absolute(EnvironmentValueOfThisProcess("FAULT_CELL_BUSYBOX")),
          work_ / applet);
    }
  }

  void TearDown() override { fs::remove_all(work_); }

  // What `commands` print, run by the guest's sh after guest/lib.sh with
  // nothing but the guest's tools and a limit of one second.
  std::string Run(const std::string &commands) {
    std::ofstream(work_ / "run.sh")
        << ". "
        << fs::absolute(EnvironmentValueOfThisProcess("FAULT_CELL_LIB"))
               .string()
        << "\nCELL_LIMIT=1\n"
        << commands << "\n";
    // The guest's tools are all there is of a PATH.
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", work_.string()}};
    std::vector<std::string> argv = {(work_ / "sh").string(),
                                     (work_ / "run.sh").string()};
    absl::StatusOr<dcfs::testonly::SpawnResult> result =
        dcfs::testonly::Spawn(argv[0], argv,
                              {.capture = dcfs::testonly::SpawnCapture::kOutput,
                               .environment = environment,
                               .replace_environment = true});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return "";
    }
    return result->output;
  }

  fs::path work_;
};

// A command that outlives the limit fails its cell, by name.
TEST_F(FaultCellTest, ACellThatDoesNotReturnFails) {
  std::string out = Run("cell hung 'sleep 30'; echo \"rc=$?\"");
  EXPECT_THAT(out, testing::HasSubstr("TEST hung FAIL (did not return"));
  EXPECT_THAT(out, testing::HasSubstr("rc=1"));
}

// One that ends with an error of its own, or works, is not touched: its
// status and output are the caller's (lib.sh may print, before them, what
// the guest has and this test's applets lack).
TEST_F(FaultCellTest, ACellThatReturnsKeepsItsStatusAndOutput) {
  EXPECT_THAT(
      Run("cell bad 'echo no; exit 3'; echo \"rc=$? $CELL_RC $CELL_OUT\""),
      testing::HasSubstr("rc=0 3 no\n"));
  EXPECT_THAT(Run("cell ok 'echo yes'; echo \"rc=$? $CELL_RC $CELL_OUT\""),
              testing::HasSubstr("rc=0 0 yes\n"));
}

// The helpers of the script run their commands through it, and nothing else
// of the script sets a limit of its own.
TEST(FaultRecoverScriptTest, TheCellsRunUnderCell) {
  std::ostringstream text;
  text << std::ifstream(EnvironmentValueOfThisProcess("FAULT_CELL_SCRIPT"))
              .rdbuf();
  std::string script = text.str();
  EXPECT_EQ(script.find("timeout "), std::string::npos);
  for (std::string_view helper :
       {"\nfails() {", "\nmay_succeed() {", "\nfill_fails() {"}) {
    size_t begin = script.find(helper);
    ASSERT_NE(begin, std::string::npos) << helper;
    size_t end = script.find("\n}\n", begin);
    EXPECT_THAT(script.substr(begin, end - begin),
                testing::HasSubstr("cell \"$"))
        << helper;
  }
}

// must_fail's text, taken from the script, as the guest runs it.
std::string MustFail() {
  std::ostringstream text;
  text << std::ifstream(EnvironmentValueOfThisProcess("FAULT_SHUTDOWN_SCRIPT"))
              .rdbuf();
  std::string script = text.str();
  size_t begin = script.find("\nmust_fail() {");
  EXPECT_NE(begin, std::string::npos);
  return script.substr(
             begin, script.find("\n}\n", begin) + kFunctionEndLength - begin) +
         "\n";
}

class MustFailTest : public FaultCellTest {
 protected:
  // The verdict line must_fail printed for a command that ends as `body`.
  std::string Verdict(const std::string &body) {
    return Run(MustFail() + "must_fail n what sh -c '" + body + "'");
  }
};

TEST_F(MustFailTest, AnErrorReplyPasses) {
  EXPECT_THAT(Verdict("echo EIO; exit 1"), testing::HasSubstr("TEST n PASS"));
  EXPECT_THAT(Verdict("exit 2"), testing::HasSubstr("TEST n PASS"));
  EXPECT_THAT(Verdict("exit 125"), testing::HasSubstr("TEST n PASS"));
}

TEST_F(MustFailTest, SuccessDidNotRunAndSignalsFail) {
  for (std::string_view body : {"exit 0", "exit 126", "exit 127", "exit 128",
                                "kill -9 $$", "kill -TERM $$", "exit 255"}) {
    EXPECT_THAT(Verdict(std::string(body)), testing::HasSubstr("TEST n FAIL"))
        << body;
  }
}

}  // namespace
