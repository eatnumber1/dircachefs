// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Judge, on canned outputs of crux-llvm: what is a proof, and what is not.
#include <string>
#include <string_view>

#include "gtest/gtest.h"
#include "tools/parser_proof/verdict.h"

namespace dcfs {
namespace {

constexpr char kProof[] =
    "[Crux] Simulating function main\n[Crux] Total paths explored: 4\n"
    "[Crux] Goal status:\n[Crux]   Total: 22\n[Crux]   Proved: 22\n"
    "[Crux]   Disproved: 0\n[Crux]   Incomplete: 0\n[Crux]   Unknown: 0\n"
    "[Crux] Overall status: Valid.\nexit 0\n";

constexpr char kDisproved[] =
    "[Crux] Found counterexample for verification goal\n"
    "[Crux]   fh:0:0: error: in main\n[Crux]   crucible_assert\n"
    "[Crux] Overall status: Invalid.\n[Crux] Total paths explored: 2\n"
    "[Crux]   Total: 14\n[Crux]   Proved: 13\n[Crux]   Disproved: 1\n"
    "[Crux]   Incomplete: 0\n[Crux]   Unknown: 0\nexit 1\n";

TEST(VerdictTest, AProofIsAProof) {
  EXPECT_TRUE(Judge("valid", kProof, "").green);
  EXPECT_FALSE(Judge("empty", kProof, "").green);
  EXPECT_FALSE(Judge("found", kProof, "fh").green);
}

TEST(VerdictTest, AGiveUpIsNotAProof) {
  std::string gave_up =
      "[Crux] Simulation timed out! Program might not be fully verified!\n"
      "[Crux] 3 paths remaining not explored\n"
      "[Crux] Overall status: Unknown (incomplete).\nexit 0\n";
  EXPECT_FALSE(Judge("valid", gave_up, "").green);
}

TEST(VerdictTest, AKilledRunIsNotAProof) {
  std::string killed = std::string(kProof);
  constexpr std::string_view kExit = "exit 0";
  killed.replace(killed.find(kExit), kExit.size(), "exit 137");
  EXPECT_FALSE(Judge("valid", killed, "").green);
}

TEST(VerdictTest, AProofWithNoGoalsIsNotAProof) {
  std::string none =
      "[Crux] Total paths explored: 0\n[Crux]   Total: 0\n"
      "[Crux]   Proved: 0\n[Crux]   Disproved: 0\n[Crux]   Incomplete: 0\n"
      "[Crux]   Unknown: 0\n[Crux] Overall status: Valid.\nexit 0\n";
  EXPECT_FALSE(Judge("valid", none, "").green);
  EXPECT_TRUE(Judge("empty", none, "").green);
}

TEST(VerdictTest, AnInternalErrorIsNotAProofNorAFind) {
  std::string crash =
      std::string(kProof) + "[Crux]   internal: error: in decode\n";
  EXPECT_FALSE(Judge("valid", crash, "").green);
  std::string found_crash =
      std::string(kDisproved) + "[Crux]   internal: error: in decode\n";
  EXPECT_FALSE(Judge("found", found_crash, "fh").green);
}

TEST(VerdictTest, AMemoryErrorIsAFindOnlyWhenTheCanaryNamesIt) {
  std::string oob =
      "[Crux] Found counterexample for verification goal\n"
      "[Crux]   internal: error: in proof_memchr\n"
      "[Crux]   Error during memory load\n[Crux] Overall status: Invalid.\n"
      "[Crux]   Total: 3\n[Crux]   Proved: 2\n[Crux]   Disproved: 1\n"
      "[Crux] Total paths explored: 1\nexit 1\n";
  EXPECT_TRUE(Judge("found", oob, "memory").green);
  EXPECT_FALSE(Judge("found", oob, "fh").green);
  EXPECT_FALSE(Judge("valid", oob, "").green);
}

TEST(VerdictTest, ACanaryNeedsTheCheckItExpects) {
  EXPECT_TRUE(Judge("found", kDisproved, "fh").green);
  EXPECT_FALSE(Judge("found", kDisproved, "verdict").green);
  EXPECT_FALSE(Judge("valid", kDisproved, "").green);
}

TEST(VerdictTest, ABannerWordIsNoFindOfTheCheckItNames) {
  // In crux's own order: the counterexamples, the status, then the banner.
  std::string real = std::string(kDisproved) +
                     "[Crux] Using pointer width: 64 for file x.bc\n";
  EXPECT_FALSE(Judge("found", real, "width").green);
  EXPECT_TRUE(Judge("found", real, "fh").green);
}

TEST(VerdictTest, OnlyAValidProofOfNothingIsAProofOfNothing) {
  std::string nothing =
      "[Crux] Total paths explored: 0\n[Crux]   Total: 0\n"
      "[Crux]   Proved: 0\n[Crux]   Disproved: 0\n"
      "[Crux]   Incomplete: 0\n[Crux]   Unknown: 0\n"
      "[Crux] Overall status: Valid.\nexit 0\n";
  EXPECT_TRUE(Judge("empty", nothing, "").green);
  EXPECT_FALSE(Judge("empty", kDisproved, "").green);
  EXPECT_FALSE(Judge("empty", kProof, "").green);
}

TEST(VerdictTest, AnUnknownModeIsNeverGreen) {
  EXPECT_FALSE(Judge("surely", kProof, "").green);
}

}  // namespace
}  // namespace dcfs
