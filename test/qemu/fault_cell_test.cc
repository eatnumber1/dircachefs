// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cells of guest/fault_recover.sh run a command through dcfs under
// `cell` (guest/lib.sh), which holds it to a limit as a hang guard. A cell
// that never returns must FAIL by name: the helpers that expect an error
// (fails, may_succeed, fill_fails) took the killed command's non-zero status
// for dcfs's error and passed. The guest's own busybox sh and timeout run the
// function; the environment names the files: FAULT_CELL_BUSYBOX,
// FAULT_CELL_LIB and FAULT_CELL_SCRIPT.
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
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace {

namespace fs = std::filesystem;

using ::dcfs::TestEnvironmentValue;

class FaultCellTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(TestEnvironmentValue("TEST_TMPDIR")) / "guest";
    fs::create_directories(work_);
    for (std::string_view applet : {"sh", "timeout", "sleep", "echo"}) {
      fs::create_symlink(
          fs::absolute(TestEnvironmentValue("FAULT_CELL_BUSYBOX")),
          work_ / applet);
    }
  }

  void TearDown() override { fs::remove_all(work_); }

  // What `commands` print, run by the guest's sh after guest/lib.sh with
  // nothing but the guest's tools and a limit of one second.
  std::string Run(const std::string &commands) {
    std::ofstream(work_ / "run.sh")
        << ". " << fs::absolute(TestEnvironmentValue("FAULT_CELL_LIB")).string()
        << "\nCELL_LIMIT=1\n"
        << commands << "\n";
    // The guest's tools are all there is of a PATH.
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", work_.string()}};
    std::vector<std::string> argv = {(work_ / "sh").string(),
                                     (work_ / "run.sh").string()};
    absl::StatusOr<dcfs::SpawnResult> result =
        dcfs::Spawn(argv[0], argv,
                    {.capture = dcfs::SpawnCapture::kOutput,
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
  text << std::ifstream(TestEnvironmentValue("FAULT_CELL_SCRIPT")).rdbuf();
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

}  // namespace
