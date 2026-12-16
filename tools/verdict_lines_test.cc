// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the verdict lines (tools/verdict_lines.h): each failure
// pattern is one, a passing verdict is a verdict and no failure, and colour is
// removed first.
#include "tools/verdict_lines.h"

#include <string_view>

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(VerdictLines, EachFailurePatternIsAFailureAndAVerdict) {
  for (std::string_view line : {
           "TEST generic/001 FAIL",
           "xfstests: generic/001 fail",
           "[  FAILED  ] Suite.Case (3 ms)",
           "not ok 4 - rename",
           "FAIL: cases/open.sh",
           "== RESULT: FAIL",
           "== RESULT: HANG-SUSPECTED",
           "trace_validate.sh: FAIL",
           "trace_validate.sh: rejected: step 3",
           "run-qemu.sh: ERROR: the guest kernel logged a failure",
       }) {
    EXPECT_TRUE(IsFailureLine(line)) << line;
    EXPECT_TRUE(IsVerdictLine(line) || line.find("ERROR:") != line.npos)
        << line;
  }
}

TEST(VerdictLines, APassingVerdictIsNoFailure) {
  for (std::string_view line : {
           "TEST generic/001 PASS",
           "xfstests: generic/001 pass",
           "[       OK ] Suite.Case (3 ms)",
           "ok 4 - rename",
           "PASS: cases/open.sh",
           "== RESULT: PASS",
           "trace_validate.sh: 12 valid",
           "ALL-TESTS-PASSED",
       }) {
    EXPECT_TRUE(IsVerdictLine(line)) << line;
    EXPECT_FALSE(IsFailureLine(line)) << line;
  }
}

TEST(VerdictLines, AnOrdinaryLineIsNeither) {
  for (std::string_view line :
       {"mounting the volume", "the test did not FAIL: it printed TEST x",
        " TEST a FAIL", ""}) {
    EXPECT_FALSE(IsVerdictLine(line)) << line;
    EXPECT_FALSE(IsFailureLine(line)) << line;
  }
}

TEST(VerdictLines, ColourIsRemovedBeforeALineIsRead) {
  std::string_view coloured = "\x1b[31;1mTEST generic/001 FAIL\x1b[0m";
  EXPECT_FALSE(IsFailureLine(coloured));
  EXPECT_EQ(LineWithoutColour(coloured), "TEST generic/001 FAIL");
  EXPECT_TRUE(IsFailureLine(LineWithoutColour(coloured)));
}

}  // namespace
}  // namespace dcfs
