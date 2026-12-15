// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the SibylFS differential test's own logic: the real
// guest/lib.sh and guest/sibylfs_lib.sh functions guest/sibylfs.sh calls, over
// canned input, under the guest's busybox ash and awk. The selection of
// scripts must refuse a bad one; the script chooser picks the hand-written
// scripts and shard K of N of the generated ones from a tarball's member
// names; no_out_of_band fails on an out-of-band warning. Verdicts and lists
// are sibylfs_report_test's; the real tools are guest/sibylfs_selftest.sh's.
// Environment, from BUILD.bazel: BUSYBOX, LIB_SH, SIBYLFS_LIB.
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

using ::testing::EndsWith;
using ::testing::HasSubstr;

// The member names of a suite's tarball, with a hand-written script at the
// top, generated ones, a checker-only one and a .tmpl copy.
constexpr char kSuite[] = "sibylfs_test_suite-0123/test-suite/";

class SibylfsLibTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        testonly::BusyboxShell shell,
        testonly::BusyboxShell::Create({"awk", "basename", "cat", "cut",
                                        "dirname", "grep", "head", "sed", "sh",
                                        "sort", "tr", "uniq", "wc"}));
    shell_ = std::make_unique<testonly::BusyboxShell>(std::move(shell));
    ASSERT_OK_AND_ASSIGN(testonly::Environment environment,
                         testonly::EnvironmentOfThisProcess());
    lib_sh_ = environment.Get("LIB_SH").value_or("");
    sibylfs_lib_ = environment.Get("SIBYLFS_LIB").value_or("");
  }

  // The function's stdout, then "rc=<status>"; stdin is `stdin_path`.
  std::string Run(const std::string &function,
                  const std::vector<std::string> &args,
                  const std::string &stdin_path = "") {
    absl::StatusOr<std::string> out = shell_->RunFunction(
        lib_sh_, {sibylfs_lib_}, function, args, stdin_path);
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  // The scripts sibylfs_scripts picks from the members for `selection`, the
  // suite's prefix removed, and the status line last.
  std::vector<std::string> Chosen(const std::string &selection) {
    std::string members =
        absl::StrCat("sibylfs_test_suite-0123/\n", kSuite, "\n");
    for (std::string_view name :
         {"README.md", "open/", "open/g0-int.trace", "open/g1-int.trace",
          "open/g2-int.trace", "open/g3-int.trace", "open/g4-int.trace",
          "open/g5-int.trace", "open/adhoc_a-int.trace",
          "open/adhoc_b-int.trace", "adhoc_c-int.trace",
          "open/g6-check-int.trace", "open.tmpl/adhoc_a-int.trace",
          "open.tmpl/readme.txt", "open/readme.txt"}) {
      absl::StrAppend(&members, kSuite, name, "\n");
    }
    EXPECT_THAT(shell_->WriteFile("members", members), absl_testing::IsOk());
    std::vector<std::string> lines = absl::StrSplit(
        Run("sibylfs_scripts", {selection}, shell_->Path("members")), '\n');
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    for (std::string &line : lines) {
      if (absl::StartsWith(line, kSuite)) line.erase(0, sizeof(kSuite) - 1);
    }
    return lines;
  }

  std::unique_ptr<testonly::BusyboxShell> shell_;
  std::string lib_sh_;
  std::string sibylfs_lib_;
};

TEST_F(SibylfsLibTest, ValidSelectionsAreAccepted) {
  for (std::string_view spec : {"adhoc", "0/16", "15/16", "adhoc,3/16",
                                "0/16,1/16,adhoc", "0/1", "07/10"}) {
    EXPECT_THAT(Run("sibylfs_spec_valid", {std::string(spec)}),
                EndsWith("rc=0\n"))
        << "the selection '" << spec << "' is accepted";
  }
}

TEST_F(SibylfsLibTest, InvalidSelectionsAreRefused) {
  for (std::string_view spec :
       {"", "adhoc_", "all", "16/16", "0/0", "1/0", "a/b", "1/", "/3", "-1/3",
        "1/2/3", "adhoc,16/16", "adhoc,,0/16", ",adhoc", "adhoc,", "adhoc 0/16",
        "0/16x"}) {
    EXPECT_THAT(Run("sibylfs_spec_valid", {std::string(spec)}),
                EndsWith("rc=1\n"))
        << "the selection '" << spec << "' is refused";
  }
}

TEST_F(SibylfsLibTest, AdhocSelectsTheHandWrittenScriptsOnceEach) {
  EXPECT_THAT(
      Chosen("adhoc"),
      testing::ElementsAre("adhoc_c-int.trace", "open/adhoc_a-int.trace",
                           "open/adhoc_b-int.trace", "rc=0"));
}

TEST_F(SibylfsLibTest, AShardIsEveryNthGeneratedScript) {
  EXPECT_THAT(Chosen("1/3"), testing::ElementsAre("open/g1-int.trace",
                                                  "open/g4-int.trace", "rc=0"));
  EXPECT_THAT(Chosen("0/3"), testing::ElementsAre("open/g0-int.trace",
                                                  "open/g3-int.trace", "rc=0"));
}

TEST_F(SibylfsLibTest, TheShardsTogetherAreEveryGeneratedScript) {
  EXPECT_THAT(
      Chosen("0/3,1/3,2/3"),
      testing::ElementsAre("open/g0-int.trace", "open/g1-int.trace",
                           "open/g2-int.trace", "open/g3-int.trace",
                           "open/g4-int.trace", "open/g5-int.trace", "rc=0"));
}

TEST_F(SibylfsLibTest, AdhocAndAShard) {
  EXPECT_THAT(
      Chosen("adhoc,2/3"),
      testing::ElementsAre("adhoc_c-int.trace", "open/adhoc_a-int.trace",
                           "open/adhoc_b-int.trace", "open/g2-int.trace",
                           "open/g5-int.trace", "rc=0"));
}

TEST_F(SibylfsLibTest, ALogWithoutOutOfBandWarningsPasses) {
  ASSERT_THAT(shell_->WriteFile("clean.log", "W1017 main.cc:351] a warning\n"),
              absl_testing::IsOk());
  EXPECT_THAT(Run("no_out_of_band", {"some-check", shell_->Path("clean.log")}),
              EndsWith("TEST some-check PASS\nrc=0\n"));
}

TEST_F(SibylfsLibTest, ALogWithAnOutOfBandWarningFailsTheCheck) {
  ASSERT_THAT(
      shell_->WriteFile("oob.log",
                        "W1017 main.cc:351] a warning\n"
                        "W1017 backing.cc:9] out-of-band change of x\n"),
      absl_testing::IsOk());
  std::string got =
      Run("no_out_of_band", {"some-check", shell_->Path("oob.log")});
  EXPECT_THAT(got, HasSubstr("out-of-band warning count: 1"));
  EXPECT_THAT(got, HasSubstr("TEST some-check FAIL ("));
  EXPECT_THAT(got, EndsWith("\nrc=0\n"));
}

TEST_F(SibylfsLibTest, ALogThatDoesNotExistCountsNone) {
  EXPECT_THAT(
      Run("no_out_of_band", {"some-check", shell_->Path("missing.log")}),
      EndsWith("TEST some-check PASS\nrc=0\n"));
}

}  // namespace
}  // namespace dcfs
