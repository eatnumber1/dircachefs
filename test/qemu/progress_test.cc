// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit test of testutil progress: the line the boot scripts print to mark a
// step, in the format `date +%s.%N` gave the shell.

#include "tools/progress.h"

#include <cstring>
#include <ctime>
#include <iostream>
#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

TEST(ProgressLineTest, TagStepAndEpochWithNineDigitNanoseconds) {
  std::timespec now = {.tv_sec = 1761800000, .tv_nsec = 42};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "begin", now),
            "PROGRESS boot1 begin 1761800000.000000042");
}

TEST(ProgressLineTest, StepWithASpace) {
  std::timespec now = {.tv_sec = 5, .tv_nsec = 999999999};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "fd_setup done", now),
            "PROGRESS boot1 fd_setup done 5.999999999");
}

std::string CaptureProgress(const char *tag, const char *step, int *rc) {
  testing::internal::CaptureStdout();
  *rc = TestutilProgress(tag, std::strlen(tag), step, std::strlen(step));
  return testing::internal::GetCapturedStdout();
}

TEST(TestutilProgressTest, PrintsOneStampedLineAndSucceeds) {
  int rc = -1;
  std::string out = CaptureProgress("boot1", "begin", &rc);
  EXPECT_EQ(rc, 0);
  EXPECT_THAT(
      out, testing::MatchesRegex("PROGRESS boot1 begin [0-9]+\\.[0-9]{9}\n"));
}

TEST(TestutilProgressTest, StepWithASpaceStaysOneField) {
  int rc = -1;
  std::string out = CaptureProgress("boot1", "fd_setup done", &rc);
  EXPECT_EQ(rc, 0);
  EXPECT_THAT(out, testing::MatchesRegex(
                       "PROGRESS boot1 fd_setup done [0-9]+\\.[0-9]{9}\n"));
}

TEST(TestutilProgressTest, SeveralCallsPrintSeveralLinesInOrder) {
  int rc = -1;
  testing::internal::CaptureStdout();
  rc = TestutilProgress("t", 1, "a", 1);
  rc |= TestutilProgress("t", 1, "b", 1);
  std::string out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(rc, 0);
  EXPECT_THAT(out, testing::MatchesRegex("PROGRESS t a [0-9]+\\.[0-9]{9}\n"
                                         "PROGRESS t b [0-9]+\\.[0-9]{9}\n"));
}

TEST(TestutilProgressTest, FailedStdoutIsExitStatusOne) {
  std::cout.setstate(std::ios_base::badbit);
  int rc = TestutilProgress("t", 1, "a", 1);
  std::cout.clear();
  EXPECT_EQ(rc, 1);
}

}  // namespace
