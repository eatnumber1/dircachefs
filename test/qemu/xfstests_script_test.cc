// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Holds guest/xfstests.sh to russ's hang policy (2026-12-11, "One generous
// limit"): no test or run of it has a time of its own, so the harness's limit
// is the only guard, and BUILD (XFSTESTS_BUILD) keeps no shard off remote
// execution for the time it takes. The script is XFSTESTS_SCRIPT.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "absl/strings/match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

std::string ReadFile(const char *path) {
  std::ostringstream out;
  out << std::ifstream(path).rdbuf();
  return out.str();
}

TEST(XfstestsHangPolicyTest, NoTimeOfItsOwn) {
  const std::string script = ReadFile(getenv("XFSTESTS_SCRIPT"));
  for (const char *timer :
       {"read -r -t", "LIMIT", "xfstests_timeout", "xfstests_budget"}) {
    EXPECT_FALSE(absl::StrContains(script, timer)) << timer;
  }
  EXPECT_THAT(script, testing::HasSubstr("hang suspected in"));
  EXPECT_FALSE(absl::StrContains(ReadFile(getenv("XFSTESTS_BUILD")),
                                 "_XFSTESTS_NO_REMOTE"));
}

// The two ordering functions of the script, run by the guest's busybox sh and
// gawk (XFSTESTS_BUSYBOX, XFSTESTS_GAWK), as the guest runs them.
std::string RunGuest(const std::string &call) {
  namespace fs = std::filesystem;
  const fs::path work = fs::path(getenv("TEST_TMPDIR")) / "order";
  fs::create_directories(work);
  for (const char *applet :
       {"sh", "dirname", "readlink", "basename", "sort", "uniq", "head"}) {
    fs::create_symlink(fs::absolute(getenv("XFSTESTS_BUSYBOX")), work / applet);
  }
  std::ofstream(work / "awk")
      << "#!" << (work / "sh").string() << "\nexec "
      << fs::absolute(getenv("XFSTESTS_GAWK")).string() << " \"$@\"\n";
  fs::permissions(work / "awk", fs::perms::owner_all);
  const std::string script = ReadFile(getenv("XFSTESTS_SCRIPT"));
  std::string functions;
  for (const char *name :
       {"xfstests_check_order() {", "xfstests_after() {", "started() {"}) {
    const size_t begin = script.find(std::string("\n") + name);
    const size_t end = script.find("\n}\n", begin);
    functions += script.substr(begin, end + 3 - begin);
  }
  std::ofstream(work / "run.sh") << functions << "\n" << call << "\n";
  FILE *pipe = popen(("/usr/bin/env -i PATH=" + work.string() + " " +
                      (work / "sh").string() + " " + (work / "run.sh").string())
                         .c_str(),
                     "r");
  std::string output;
  char buffer[4096];
  while (size_t got = fread(buffer, 1, sizeof buffer, pipe)) {
    output.append(buffer, got);
  }
  pclose(pipe);
  fs::remove_all(work);
  return output;
}

// check sorts its tests numerically: a batch given out of order, as
// xfstests_run= can, is run (and named as started) in that order.
TEST(XfstestsStartedTest, CheckRunsABatchInNumericOrder) {
  EXPECT_EQ(RunGuest("xfstests_check_order generic/010 generic/002 generic/007 "
                     "generic/002"),
            "generic/002\ngeneric/007\ngeneric/010\n");
}

// A result gives its test's turn up with all before it: a test check skipped
// is not named after a later one has a result.
TEST(XfstestsStartedTest, AResultEndsEveryTurnUpToItsOwn) {
  const std::string pending = "'generic/002\ngeneric/007\ngeneric/010'";
  EXPECT_EQ(RunGuest("xfstests_after " + pending + " generic/002"),
            "generic/007\ngeneric/010\n");
  EXPECT_EQ(RunGuest("xfstests_after " + pending + " generic/010"), "");
  EXPECT_EQ(RunGuest("xfstests_after " + pending + " generic/007"),
            "generic/010\n");
}

// Which line a hang would read as: a test, or check finishing once every
// pending test has had its result.
TEST(XfstestsStartedTest, NothingPendingIsCheckFinishing) {
  EXPECT_THAT(
      RunGuest("started 'generic/007\ngeneric/010'"),
      testing::StartsWith("xfstests: generic/007 started (hang suspected in "
                          "generic/007 if"));
  EXPECT_THAT(RunGuest("started ''"),
              testing::StartsWith("xfstests: check finishing (hang suspected "
                                  "in check's exit"));
}

// check's startup, before any test is named, has a line of its own in the
// script (the run is not exercised here: the guest runs it).
TEST(XfstestsHangPolicyTest, CheckStartingIsLoggedBeforeAnyTestIsNamed) {
  const std::string script = ReadFile(getenv("XFSTESTS_SCRIPT"));
  const size_t starting = script.find("xfstests: check starting (hang");
  const size_t first = script.find("started \"$rb_pending\"");
  ASSERT_NE(starting, std::string::npos);
  ASSERT_NE(first, std::string::npos);
  EXPECT_LT(starting, first);
}

// check that prints nothing and exits has begun no test: the first test is
// named only after the line that says check is done has been ruled out.
TEST(XfstestsHangPolicyTest, NoTestIsNamedAfterCheckIsDone) {
  const std::string script = ReadFile(getenv("XFSTESTS_SCRIPT"));
  const size_t done = script.find("xfstests-check-done*) break ;;");
  const size_t first = script.find("rb_began\" = 0 ] && started");
  ASSERT_NE(done, std::string::npos);
  ASSERT_NE(first, std::string::npos);
  EXPECT_LT(done, first);
}

}  // namespace
