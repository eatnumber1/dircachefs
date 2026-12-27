// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `generate` and `run` on testdata/tiny.tla, with the real TLC on each mutant.
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/command_harness.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::SizeIs;

class TlaEndToEndTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(tiny_, ScriptReadFile(ScriptPathFromEnv("TINY_TLA")));
    ASSERT_OK_AND_ASSIGN(std::string config,
                         ScriptReadFile(ScriptPathFromEnv("TINY_CFG")));
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(
        harness_, CommandHarness::Create(name, {{"formal/tiny.tla", tiny_},
                                                {"formal/tiny.cfg", config}}));
    harness_->flags().lang = "tla";
    harness_->flags().modules = {"formal/tiny.tla"};
    harness_->flags().arid = ScriptPathFromEnv("TLA_ARID");
    harness_->flags().sets = ScriptPathFromEnv("TLA_SETS");
    harness_->flags().killers = "//formal:tiny_test";
    harness_->host().Fake("gate", [this](const ProgramRequest &request) {
      return Bazel(request);
    });
  }

  // As a tlc_test that expects no violation.
  absl::StatusOr<ProgramOutcome> Bazel(const ProgramRequest &request) {
    if (!absl::c_contains(request.argv, "test")) return ProgramOutcome();
    ASSIGN_OR_RETURN(std::string java, ProgramOfEnv("JDK_FILES", "/bin/java"));
    ASSIGN_OR_RETURN(
        ScriptOutcome tlc,
        RunScript(java,
                  {"-XX:+UseSerialGC", "-jar", ScriptPathFromEnv("TLA2TOOLS"),
                   "-workers", "1", "-metadir", harness_->PathOf("states"),
                   "-config", "tiny.cfg", "tiny"},
                  {.directory = absl::StrCat(request.directory, "/formal")}));
    if (tlc.exit_code == 0 &&
        absl::StrContains(tlc.output, "No error has been found")) {
      return ProgramOutcome();
    }
    constexpr int kTestsFailed = 3;
    return ProgramOutcome{
        .exit_code = kTestsFailed,
        .output = absl::StrCat(
            "FAIL: //formal:tiny_test (see test.log)\n"
            "Test output for //formal:tiny_test:\n",
            tlc.output, "\ntlc_test: TLC exited with status ", tlc.exit_code,
            "\ntlc_test: FAIL: expected TLC to find no error\n")};
  }

  // The one mutant of the definition whose operator begins with `op`.
  absl::StatusOr<PlannedMutant> Find(std::string_view function,
                                     std::string_view op,
                                     std::string_view before) {
    harness_->flags().all = true;
    harness_->flags().out = harness_->PathOf("all.json");
    RETURN_IF_ERROR(harness_->Run("generate").status());
    ASSIGN_OR_RETURN(std::string json, ReadFileToString(harness_->flags().out));
    ASSIGN_OR_RETURN(std::vector<PlannedMutant> mutants, ParseMutants(json));
    std::erase_if(mutants, [&](const PlannedMutant &planned) {
      return planned.mutant.function != function ||
             !planned.mutant.op.starts_with(op) ||
             planned.mutant.before != before;
    });
    EXPECT_THAT(mutants, SizeIs(1));
    if (mutants.empty()) return NotFoundErrorBuilder() << op;
    return mutants[0];
  }

  std::string tiny_;
  absl_nonnull std::unique_ptr<CommandHarness> harness_;
};

TEST_F(TlaEndToEndTest, TellsAKillASurvivorAndAnInvalidMutantApart) {
  // The counter passes its bound.
  ASSERT_OK_AND_ASSIGN(PlannedMutant guard, Find("Inc", "drop-guard", "x < 3"));
  // Nothing checks for a deadlock.
  ASSERT_OK_AND_ASSIGN(PlannedMutant idle,
                       Find("Next", "drop-disjunct", "Idle"));
  // The configuration does not name the invariant.
  ASSERT_OK_AND_ASSIGN(PlannedMutant logged,
                       Find("Logged", "relational", "<="));
  PlannedMutant garbage = guard;
  garbage.mutant.replacement = "TRUE /\\ (";
  ASSERT_THAT(harness_->PutMutants({guard, idle, logged, garbage}), IsOk());
  EXPECT_THAT(harness_->Run("run"), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(std::vector<MutantResult> results, harness_->Results());
  ASSERT_THAT(results, SizeIs(4));
  EXPECT_EQ(results[0].status, MutantStatus::kKilled);
  EXPECT_EQ(results[0].killer, "//formal:tiny_test");
  EXPECT_EQ(results[1].status, MutantStatus::kSurvived);
  EXPECT_EQ(results[2].status, MutantStatus::kSurvived);
  EXPECT_EQ(results[3].status, MutantStatus::kInvalid);
  EXPECT_THAT(harness_->printed(), AllOf(HasSubstr("SURVIVOR formal/tiny.tla"),
                                         HasSubstr("in Next: drop-disjunct"),
                                         HasSubstr("INVALID formal/tiny.tla")));
  EXPECT_THAT(harness_->repository().Git({"status", "--porcelain"}),
              IsOkAndHolds(""));
}

TEST_F(TlaEndToEndTest, RunsNoMutantOfAModelThatDoesNotParse) {
  ASSERT_OK_AND_ASSIGN(PlannedMutant guard, Find("Inc", "drop-guard", "x < 3"));
  ASSERT_THAT(
      harness_->repository().Commit(
          {{"formal/tiny.tla", absl::StrReplaceAll(tiny_, {{"Logged ==",
                                                            "Broken == (\n"
                                                            "Logged =="}})}}),
      IsOk());
  ASSERT_THAT(harness_->PutMutants({guard}), IsOk());
  EXPECT_THAT(harness_->Run("run"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("fail on the unmutated tree")));
}

}  // namespace
}  // namespace dcfs
