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
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

class FaultCellTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(getenv("TEST_TMPDIR")) / "guest";
    fs::create_directories(work_);
    for (const char *applet : {"sh", "timeout", "sleep", "echo"}) {
      fs::create_symlink(fs::absolute(getenv("FAULT_CELL_BUSYBOX")),
                         work_ / applet);
    }
  }

  void TearDown() override { fs::remove_all(work_); }

  // What `commands` print, run by the guest's sh after guest/lib.sh with
  // nothing but the guest's tools and a limit of one second.
  std::string Run(const std::string &commands) {
    std::ofstream(work_ / "run.sh")
        << ". " << fs::absolute(getenv("FAULT_CELL_LIB")).string()
        << "\nCELL_LIMIT=1\n"
        << commands << "\n";
    const std::string command = absl::StrCat(
        "/usr/bin/env -i PATH=", work_.string(), " ", (work_ / "sh").string(),
        " ", (work_ / "run.sh").string(), " 2>&1");
    FILE *pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
      ADD_FAILURE() << "popen failed";
      return "";
    }
    std::string output;
    char buffer[4096];
    while (size_t got = fread(buffer, 1, sizeof buffer, pipe)) {
      output.append(buffer, got);
    }
    pclose(pipe);
    return output;
  }

  fs::path work_;
};

// A command that outlives the limit fails its cell, by name.
TEST_F(FaultCellTest, ACellThatDoesNotReturnFails) {
  const std::string out = Run("cell hung 'sleep 30'; echo \"rc=$?\"");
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
  text << std::ifstream(getenv("FAULT_CELL_SCRIPT")).rdbuf();
  const std::string script = text.str();
  EXPECT_EQ(script.find("timeout "), std::string::npos);
  for (const char *helper :
       {"\nfails() {", "\nmay_succeed() {", "\nfill_fails() {"}) {
    const size_t begin = script.find(helper);
    ASSERT_NE(begin, std::string::npos) << helper;
    const size_t end = script.find("\n}\n", begin);
    EXPECT_THAT(script.substr(begin, end - begin),
                testing::HasSubstr("cell \"$"))
        << helper;
  }
}

// must_fail's text, taken from the script, as the guest runs it.
std::string MustFail() {
  std::ostringstream text;
  text << std::ifstream(getenv("FAULT_SHUTDOWN_SCRIPT")).rdbuf();
  const std::string script = text.str();
  const size_t begin = script.find("\nmust_fail() {");
  EXPECT_NE(begin, std::string::npos);
  return script.substr(begin, script.find("\n}\n", begin) + 3 - begin) + "\n";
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
  for (const char *body : {"exit 0", "exit 126", "exit 127", "exit 128",
                           "kill -9 $$", "kill -TERM $$", "exit 255"}) {
    EXPECT_THAT(Verdict(body), testing::HasSubstr("TEST n FAIL")) << body;
  }
}

}  // namespace
