// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coverage pipeline of the guest tests, on the host: an instrumented
// program runs, its profiles go through ExportProfiles as cov_collect sends a
// guest's, and the lcov shows the function that ran with hits and the
// one that did not with none. A report that is
// empty, or that leaves out what was not run or could not be read, is refused.
// Environment: LLVM_PROFDATA, LLVM_COV, BUSYBOX, COV_FIXTURE and
// COV_FORK_FIXTURE name the files.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/profile_export.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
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

  // Makes the lcov of the directory's profiles of `object`, in out.lcov.
  absl::Status Export(std::string_view object) const {
    return ExportProfiles({.llvm_profdata = ScriptPathFromEnv("LLVM_PROFDATA"),
                           .llvm_cov = llvm_cov_},
                          directory_, {ScriptPathFromEnv(object)}, Lcov());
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
  ASSERT_THAT(Export("COV_FIXTURE"), IsOk());
  std::string lcov = LcovText();
  EXPECT_THAT(lcov, HasSubstr(absl::StrCat("SF:", kSource, "\n")));
  EXPECT_THAT(lcov, ContainsRegex("\nFNDA:1,[^\n]*Covered"));
  EXPECT_THAT(lcov, ContainsRegex("\nFNDA:0,[^\n]*Uncovered"));
  EXPECT_THAT(lcov, Not(HasSubstr("testonly")));
}

// Busybox under the name `false` fails and prints nothing.
TEST_F(CovFixtureTest, AFailedLlvmCovIsNoEmptyReport) {
  llvm_cov_ = directory_ + "/false";
  ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("BUSYBOX"), llvm_cov_),
              IsOk());
  EXPECT_THAT(Export("COV_FIXTURE"), Not(IsOk()));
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
  testing::internal::CaptureStderr();
  absl::Status exported = Export("COV_FIXTURE");
  std::string said = testing::internal::GetCapturedStderr();
  EXPECT_THAT(exported, StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(said,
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
  absl::Status Report() const {
    Profile("COV_FORK_FIXTURE", {std::string(GetParam())}, "%m%c.profraw");
    return Export("COV_FORK_FIXTURE");
  }
};

using CovForkArtifactTest = CovForkTest;

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CovForkArtifactTest, IsRefusedNamingTheLine) {
  testing::internal::CaptureStderr();
  absl::Status reported = Report();
  std::string said = testing::internal::GetCapturedStderr();
  EXPECT_THAT(reported, StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(said, ContainsRegex("cov_fork_fixture\\.cc:[0-9]+ "));
}
// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Modes, CovForkArtifactTest,
                         testing::Values("twice", "exec"));

using CovForkApartTest = CovForkTest;

// The child's life is in a function of its own.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CovForkApartTest, IsAccepted) {
  EXPECT_THAT(Report(), IsOk());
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
