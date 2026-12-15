// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit test of testutil progress: the line the boot scripts print to mark a
// step, in the format `date +%s.%N` gave the shell.

#include "tools/progress.h"

#include <cstddef>
#include <ctime>
#include <iostream>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// chosen: a realtime clock reading in the window the test was written in
// (2025-10-30), so the line's seconds have their usual ten digits.
constexpr std::time_t kEpochSeconds = 1761800000;
// chosen: a nanosecond count with a leading zero in its nine-digit field.
constexpr int kSmallNanoseconds = 42;
// chosen: the largest value the nine-digit nanosecond field can show.
constexpr int kLargestNanoseconds = 999999999;
// chosen: a whole-second reading small enough to read as a count.
constexpr std::time_t kFewSeconds = 5;

TEST(ProgressLineTest, TagStepAndEpochWithNineDigitNanoseconds) {
  std::timespec now = {.tv_sec = kEpochSeconds, .tv_nsec = kSmallNanoseconds};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "begin", now),
            "PROGRESS boot1 begin 1761800000.000000042");
}

TEST(ProgressLineTest, StepWithASpace) {
  std::timespec now = {.tv_sec = kFewSeconds, .tv_nsec = kLargestNanoseconds};
  EXPECT_EQ(dcfs_tools::ProgressLine("boot1", "fd_setup done", now),
            "PROGRESS boot1 fd_setup done 5.999999999");
}

std::string CaptureProgress(std::string_view tag, std::string_view step,
                            int *rc) {
  testing::internal::CaptureStdout();
  *rc = TestutilProgress(tag.data(), tag.size(), step.data(), step.size());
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
