// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coverage pipeline of the guest tests, on the host: an instrumented
// program runs, its profiles go through scripts/cov-lcov.sh as run-qemu.sh
// sends a guest's, and the lcov shows the function that ran with hits and the
// one that did not with none (scripts/check-lcov.sh --zero). A report that is
// empty, or that leaves out what was not run or could not be read, is refused.
// Environment: COV_LCOV, CHECK_LCOV, LLVM_PROFDATA, LLVM_COV, BUSYBOX,
// COV_FIXTURE and COV_FORK_FIXTURE name the files; HOST_SH_LAUNCHER runs a
// script with the declared host tools (DCFS_HOST_TOOLS) as its whole PATH.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kSource = "test/qemu/testdata/cov_fixture.cc";

class CoveragePipelineTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("profiles"));
  }

  // Runs the program the variable `name` holds, whose profile goes into the
  // directory under a name of `pattern`.
  void Profile(std::string_view name, const std::vector<std::string> &arguments,
               std::string_view pattern) const {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"LLVM_PROFILE_FILE", absl::StrCat(directory_, "/", pattern)}};
    ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                         RunScript(ScriptPathFromEnv(name), arguments,
                                   {.environment = environment}));
    ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  }

  // What a script says, run with the declared host tools.
  static ScriptOutcome RunHostScript(std::string_view name,
                                     std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), ScriptPathFromEnv(name));
    absl::StatusOr<ScriptOutcome> outcome =
        RunScript(ScriptPathFromEnv("HOST_SH_LAUNCHER"), arguments);
    EXPECT_THAT(outcome.status(), IsOk());
    return outcome.ok() ? *outcome
                        : ScriptOutcome{.exit_code = -1,
                                        .output = outcome.status().ToString()};
  }

  // The lcov of the directory's profiles of `object`, in out.lcov.
  ScriptOutcome Export(std::string_view object) const {
    return RunHostScript(
        "COV_LCOV", {ScriptPathFromEnv("LLVM_PROFDATA"), llvm_cov_, directory_,
                     Lcov(), ScriptPathFromEnv(object)});
  }
  static ScriptOutcome Check(std::vector<std::string> arguments) {
    return RunHostScript("CHECK_LCOV", std::move(arguments));
  }

  std::string Lcov() const { return directory_ + "/out.lcov"; }
  std::string LcovText() const {
    absl::StatusOr<std::string> text = ScriptReadFile(Lcov());
    EXPECT_THAT(text.status(), IsOk());
    return text.ok() ? *text : "";
  }

  std::string directory_;
  std::string llvm_cov_ = ScriptPathFromEnv("LLVM_COV");
};

class CovFixtureTest : public CoveragePipelineTest {
 protected:
  void SetUp() override {
    CoveragePipelineTest::SetUp();
    Profile("COV_FIXTURE", {}, "good.profraw");
  }
};

TEST_F(CovFixtureTest, WhatRanHasHitsAndWhatDidNotHasNone) {
  ScriptOutcome made = Export("COV_FIXTURE");
  ASSERT_EQ(made.exit_code, 0) << made.output;
  std::string source(kSource);
  ScriptOutcome uncovered = Check({Lcov(), source, "--zero", "Uncovered"});
  EXPECT_EQ(uncovered.exit_code, 0) << uncovered.output << LcovText();
  ScriptOutcome covered = Check({Lcov(), source, "--zero", "Covered"});
  EXPECT_NE(covered.exit_code, 0);
  EXPECT_THAT(covered.output,
              HasSubstr("function Covered has 1 hits, expected 0"));
  ScriptOutcome missing = Check({Lcov(), "no/such/file.cc"});
  EXPECT_NE(missing.exit_code, 0);
  EXPECT_THAT(missing.output, HasSubstr("no SF:no/such/file.cc record"));
}

TEST_F(CovFixtureTest, TheCheckRefusesAnEmptyReport) {
  ASSERT_THAT(ScriptWriteFile(Lcov(), ""), IsOk());
  ScriptOutcome outcome = Check({Lcov(), std::string(kSource)});
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_THAT(outcome.output, HasSubstr("is empty or missing"));
}

TEST_F(CovFixtureTest, TheCheckRefusesASourceThatDidNotRun) {
  std::string source(kSource);
  ASSERT_THAT(ScriptWriteFile(Lcov(), absl::StrCat("SF:", source,
                                                   "\nFNDA:0,Other\nLH:0\n"
                                                   "end_of_record\n")),
              IsOk());
  ScriptOutcome none = Check({Lcov(), source});
  EXPECT_NE(none.exit_code, 0);
  EXPECT_THAT(none.output, HasSubstr("has no executed line"));
}

TEST_F(CovFixtureTest, TheCheckRefusesAFunctionTheReportLacks) {
  std::string source(kSource);
  ASSERT_THAT(ScriptWriteFile(Lcov(), absl::StrCat("SF:", source,
                                                   "\nFNDA:0,Other\nLH:1\n"
                                                   "end_of_record\n")),
              IsOk());
  ScriptOutcome absent = Check({Lcov(), source, "--zero", "Uncovered"});
  EXPECT_NE(absent.exit_code, 0);
  EXPECT_THAT(absent.output, HasSubstr("function Uncovered is not in the"));
}

// Busybox under the name `false` fails and prints nothing.
TEST_F(CovFixtureTest, AFailedLlvmCovIsNoEmptyReport) {
  llvm_cov_ = directory_ + "/false";
  ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("BUSYBOX"), llvm_cov_),
              IsOk());
  ScriptOutcome outcome = Export("COV_FIXTURE");
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
}

// A process killed as it writes its profile leaves a truncated one, and the
// guest's tar can leave a link to nothing.
TEST_F(CovFixtureTest, EachUnreadableProfileIsNamed) {
  ASSERT_OK_AND_ASSIGN(std::string whole,
                       ScriptReadFile(directory_ + "/good.profraw"));
  ASSERT_THAT(ScriptWriteFile(directory_ + "/cut.profraw",
                              whole.substr(0, whole.size() / 2)),
              IsOk());
  ASSERT_THAT(syscalls::symlink("/nonexistent", directory_ + "/gone.profraw"),
              IsOk());
  ScriptOutcome outcome = Export("COV_FIXTURE");
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_THAT(outcome.output,
              AllOf(HasSubstr("unreadable profile " + directory_ + "/cut."),
                    HasSubstr("unreadable profile " + directory_ + "/gone."),
                    Not(HasSubstr("good.profraw"))));
}

// Forks under continuous mode, the guests' (`%c`): the processes share the
// profile's counters. A function that returns in both (`twice`), or whose
// child execs in it (`exec`), gives llvm-cov a negative count to derive,
// which would pass for a taken branch (docs/coverage.md).
class CovForkTest : public CoveragePipelineTest,
                    public testing::WithParamInterface<std::string_view> {
 protected:
  ScriptOutcome Report() const {
    Profile("COV_FORK_FIXTURE", {std::string(GetParam())}, "%m%c.profraw");
    return Export("COV_FORK_FIXTURE");
  }
};

using CovForkArtifactTest = CovForkTest;

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CovForkArtifactTest, IsRefusedNamingTheLine) {
  ScriptOutcome outcome = Report();
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_THAT(outcome.output, ContainsRegex("cov_fork_fixture\\.cc:[0-9]+ "));
}
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Modes, CovForkArtifactTest,
                         testing::Values("twice", "exec"));

using CovForkApartTest = CovForkTest;

// The child's life is in a function of its own.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CovForkApartTest, IsAccepted) {
  ScriptOutcome outcome = Report();
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(outcome.output, Not(HasSubstr("cov_fork_fixture.cc:")));
  EXPECT_THAT(LcovText(),
              ContainsRegex("(^|\n)SF:[^\n]*cov_fork_fixture\\.cc\n"));
  if (GetParam() != "split") return;
  // The parent's work and the child's each ran once.
  for (std::string_view name : {"Parent", "Child"}) {
    EXPECT_THAT(LcovText(),
                ContainsRegex(absl::StrCat("\nFNDA:1,[^\n]*", name)));
  }
}
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Modes, CovForkApartTest,
                         testing::Values("split", "execsplit"));

}  // namespace
}  // namespace dcfs
