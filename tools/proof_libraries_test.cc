// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A library that only a proof's `bitcode` reads is not built as native code.
// `//...` names every target without the tag `manual`: the proofs' 4,000
// libraries were compiled, archived and linked in each whole build, and nothing
// read the result. The genquery lists those without the tag. Another lists the
// verdicts on proofs that other tests would wait for, and a third the copies of
// a source with a defect planted in it that clang-tidy reads.
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

TEST(ProofLibrariesTest, NoneIsBuiltNatively) {
  EXPECT_THAT(dcfs::ReadFileToString(dcfs::RequiredVariable("BUILT_NATIVELY")),
              IsOkAndHolds(::testing::IsEmpty()))
      << "libraries that a `bitcode` reads and `//...` builds; fix: give each "
         "`tags = NOT_BUILT_NATIVELY` (@bedrock//bedrock/proof:bitcode.bzl)";
}

// The gate runs the quick tests of //tools first, and the others wait for them.
// A proof takes minutes: after a change of a header that most of dcfs includes
// they took 10 to 15 of a presubmit's 30, before a guest test began.
TEST(ProofLibrariesTest, NoTestWaitsForAProof) {
  EXPECT_THAT(
      dcfs::ReadFileToString(dcfs::RequiredVariable("AHEAD_OF_THE_TESTS")),
      IsOkAndHolds(::testing::IsEmpty()))
      << "verdicts without the tag `slow-build`; fix: make each with "
         "verdict_test (@bedrock//bedrock/proof:verdict_test.bzl)";
}

// Such a copy differs from its source, which clang-tidy reads, only by the
// planted defect. After a change of a header of dcfs they were 536 of the 584
// files it read, and the presubmit's other stages waited 7 to 13 minutes.
TEST(ProofLibrariesTest, ClangTidyReadsNoPlantedSource) {
  EXPECT_THAT(
      dcfs::ReadFileToString(dcfs::RequiredVariable("PLANTED_SOURCES_READ")),
      IsOkAndHolds(::testing::IsEmpty()))
      << "copies that //tools:style_checks_test reads; style_findings_here "
         "(tools/style_checks.bzl) has to leave out the target of each";
}

// Against a rule with another name, of which the three lists above are empty.
TEST(ProofLibrariesTest, TheListsAreOfRulesThatExist) {
  absl::StatusOr<std::string> rules =
      dcfs::ReadFileToString(dcfs::RequiredVariable("PROOF_RULES"));
  ASSERT_THAT(rules, IsOk());
  for (std::string_view rule : {"bitcode rule ", "_verdict_test rule ",
                                "plant_source rule ", "style_findings rule "}) {
    EXPECT_TRUE(absl::StrContains(*rules, rule))
        << "no " << rule << "is in the build: its name in the queries of "
        << "//tools:proof_libraries_test is an old one";
  }
}

}  // namespace
