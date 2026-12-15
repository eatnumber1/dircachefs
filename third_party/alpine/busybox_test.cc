// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host-side test of the guest's busybox, Alpine's busybox-static:
// it is statically linked, has every applet the guest scripts use and the
// features they rely on (busybox_check.h). Needs neither root nor kernel
// control. The binary is BUSYBOX.
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/alpine/busybox_check.h"
#include "tools/script_test.h"

namespace dcfs::busybox {
namespace {

namespace fs = std::filesystem;

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::dcfs::script_test::Outcome;

std::string Busybox() { return script_test::PathFromEnv("BUSYBOX"); }

TEST(BusyboxTest, IsStaticallyLinked) {
  EXPECT_THAT(IsStaticallyLinked(Busybox()), IsOkAndHolds(true))
      << Busybox() << " is dynamically linked (has a PT_INTERP segment)";
}

// busybox --help exits nonzero; just check it does not crash.
TEST(BusyboxTest, HelpRuns) {
  ASSERT_OK_AND_ASSIGN(Outcome run,
                       script_test::RunScript(Busybox(), {"--help"}));
  EXPECT_LT(run.exit_code, 128) << run.output;
}

TEST(BusyboxTest, EveryAppletTheGuestScriptsUseIsPresent) {
  ASSERT_OK_AND_ASSIGN(
      Outcome list,
      script_test::RunScript(Busybox(), {"--list"},
                             {.capture = script_test::Capture::kStdout}));
  ASSERT_EQ(list.exit_code, 0);
  EXPECT_EQ(MissingAppletsMessage(list.output), "");
}

// `--list` only proves an applet exists. Several features whose symbols are
// off by default fail silently in the guests (review L2): `dd conv=` exits 1
// with no message, an unsorted `ls` changes order without an error, and
// `$(md5sum a) = $(md5sum b)` passes vacuously when both sides are empty. Each
// check below runs the feature and compares the output to a known value; the
// busybox under test is the only thing on PATH.
class BusyboxFeatureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, script_test::NewDirectory("work"));
    ASSERT_OK_AND_ASSIGN(
        Outcome list,
        script_test::RunScript(Busybox(), {"--list"},
                               {.capture = script_test::Capture::kStdout}));
    fs::create_directories(work_ + "/bin");
    for (std::string_view applet :
         absl::StrSplit(list.output, '\n', absl::SkipEmpty())) {
      fs::create_symlink(Busybox(), absl::StrCat(work_, "/bin/", applet));
    }
    environment_ = {{"PATH", work_ + "/bin"}};
  }

  // What the applet prints with `args` (standard input from `input` if not
  // empty) without its trailing newlines, as $(...) gives it; a failing
  // applet is a failure of the test.
  std::string Do(const std::string &applet,
                 const std::vector<std::string> &args,
                 std::string_view input = "") {
    std::string stdin_path;
    if (!input.empty()) {
      stdin_path = work_ + "/stdin";
      EXPECT_THAT(script_test::WriteFile(stdin_path, input), IsOk());
    }
    absl::StatusOr<Outcome> run =
        script_test::RunScript(work_ + "/bin/" + applet, args,
                               {.capture = script_test::Capture::kStdout,
                                .stdin_file = stdin_path,
                                .directory = work_,
                                .environment = environment_});
    EXPECT_THAT(run, IsOk());
    EXPECT_EQ(run->exit_code, 0) << applet << " " << absl::StrJoin(args, " ");
    return std::string(absl::StripTrailingAsciiWhitespace(
        absl::StripSuffix(run->output, "\n")));
  }

  // The sorted lines of the output on one line.
  static std::string Joined(std::string_view output) {
    std::vector<std::string> lines =
        absl::StrSplit(output, '\n', absl::SkipEmpty());
    absl::c_sort(lines);
    return absl::StrJoin(lines, " ");
  }

  void Put(const std::string &name, std::string_view contents) {
    ASSERT_THAT(script_test::WriteFile(work_ + "/" + name, contents), IsOk());
  }

  std::string work_;
  std::vector<std::pair<std::string, std::string>> environment_;
};

TEST_F(BusyboxFeatureTest, AshRunsArithmeticCommandAndTestBracket) {
  EXPECT_EQ(Do("sh", {"-c", "i=3; echo $((i + 4))"}), "7") << "ash-arith";
  EXPECT_EQ(Do("sh", {"-c", "command echo ok"}), "ok") << "ash-command-builtin";
  EXPECT_EQ(
      Do("sh", {"-c", "if [ -d \"$1\" ]; then echo yes; fi", "sh", work_}),
      "yes")
      << "test-bracket";
}

TEST_F(BusyboxFeatureTest, StatPrintsTheFormatsTheGuestsUse) {
  Put("f", "");
  Do("chmod", {"640", "f"});
  EXPECT_EQ(Do("stat", {"-c", "%a", "f"}), "640") << "stat-c";
  EXPECT_EQ(Do("stat", {"-c", "%u %g", "f"}),
            absl::StrCat(Do("id", {"-u"}), " ", Do("id", {"-g"})))
      << "stat-c-uid-gid";
  EXPECT_NE(Do("stat", {"-f", "-c", "%t", work_}), "")
      << "stat -f -c %t printed nothing";
}

TEST_F(BusyboxFeatureTest, FindHasTheOptionsTheGuestsUse) {
  Do("mkdir", {"-p", "t/a", "t/skip/deep", "t/b"});
  Put("t/a/x", "");
  Put("t/b/y", "");
  Put("t/skip/deep/z", "");
  EXPECT_EQ(Joined(Do("find", {"t", "(", "-path", "t/skip", ")", "-prune", "-o",
                               "-type", "f", "-print"})),
            "t/a/x t/b/y")
      << "find-path-prune";
  EXPECT_EQ(Joined(Do("find", {"t", "-maxdepth", "1"})), "t t/a t/b t/skip")
      << "find-maxdepth";
  EXPECT_EQ(Joined(Do("find",
                      {"t", "-mindepth", "1", "-maxdepth", "1", "-type", "d"})),
            "t/a t/b t/skip")
      << "find-mindepth-type-d";
  EXPECT_EQ(Joined(Do("find", {"t/a", "t/b", "-type", "f", "-exec", "basename",
                               "{}", ";"})),
            "x y")
      << "find-exec";
}

TEST_F(BusyboxFeatureTest, HeadAndTailTakeTheCountsTheGuestsUse) {
  Put("h", "abcdefgh");
  EXPECT_EQ(Do("head", {"-c", "4", "h"}), "abcd") << "head-c";
  EXPECT_EQ(Do("head", {"-n", "1", "h"}), "abcdefgh") << "head-n";
  // pjdfstest's misc.sh expect() pipes every result through `tail -1`.
  EXPECT_EQ(Do("tail", {"-1"}, "a\nb\n"), "b") << "tail-1";
}

TEST_F(BusyboxFeatureTest, SleepTakesAFractionAndTimeoutRuns) {
  Do("sleep", {"0.01"});
  Do("timeout", {"1", "sleep", "0"});
}

TEST_F(BusyboxFeatureTest, DdHasConvNotruncAndConvFsync) {
  Put("d", "hello world");
  Do("dd", {"of=d", "conv=notrunc"}, "HELLO");
  EXPECT_EQ(Do("cat", {"d"}), "HELLO world") << "dd-conv-notrunc";
  Do("dd",
     {"if=/dev/zero", "of=d2", "count=2", "ibs=512", "obs=512", "conv=fsync"});
  ASSERT_OK_AND_ASSIGN(std::string d2, script_test::ReadFile(work_ + "/d2"));
  EXPECT_EQ(absl::StripAsciiWhitespace(Do("wc", {"-c"}, d2)), "1024")
      << "dd-size";
}

TEST_F(BusyboxFeatureTest, LsIsSortedAndRecursive) {
  Do("mkdir", {"sorted"});
  for (std::string_view name : {"zz", "mm", "aa", "kk", "bb"}) {
    Put(absl::StrCat("sorted/", name), "");
  }
  EXPECT_EQ(absl::StrCat(
                absl::StrReplaceAll(Do("ls", {"sorted"}), {{"\n", " "}}), " "),
            "aa bb kk mm zz ")
      << "ls-sorted";
  EXPECT_EQ(
      absl::StrCat(
          absl::StrReplaceAll(Do("ls", {"-R", "sorted"}), {{"\n", "|"}}), "|"),
      "sorted:|aa|bb|kk|mm|zz|")
      << "ls-recursive";
}

TEST_F(BusyboxFeatureTest, Md5sumAndTouchDHaveTheirFeatures) {
  EXPECT_EQ(Do("md5sum", {}, "hello world"),
            "5eb63bbbe01eeed093cb22bb8f5acdc3  -")
      << "md5sum";
  Do("touch", {"-d", "2001-02-03 04:05:06", "tm"});
  EXPECT_EQ(Do("date", {"-r", "tm", "+%F"}), "2001-02-03") << "touch-d";
}

// mount -o flags: the option table (FEATURE_MOUNT_FLAGS) names noatime and
// strictatime; without the feature only ro/rw/remount exist. The strings are
// only in the binary when the feature is built in.
TEST(BusyboxMountTest, MountOptionFlagsAreCompiledIn) {
  ASSERT_OK_AND_ASSIGN(std::string binary, script_test::ReadFile(Busybox()));
  for (std::string_view option : {"noatime", "strictatime"}) {
    EXPECT_TRUE(absl::StrContains(binary, option))
        << "mount option '" << option
        << "' not in the binary (FEATURE_MOUNT_FLAGS off?)";
  }
}

}  // namespace
}  // namespace dcfs::busybox
