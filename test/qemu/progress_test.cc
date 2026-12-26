// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit test of testutil progress: the line the boot scripts print to mark a
// step, in the format `date +%s.%N` gave the shell.

#include "tools/base/progress.h"

#include <stdio_ext.h>
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::absl_testing::IsOk;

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
  EXPECT_EQ(dcfs::ProgressLine("boot1", "begin", now),
            "PROGRESS boot1 begin 1761800000.000000042");
}

TEST(ProgressLineTest, StepWithASpace) {
  std::timespec now = {.tv_sec = kFewSeconds, .tv_nsec = kLargestNanoseconds};
  EXPECT_EQ(dcfs::ProgressLine("boot1", "fd_setup done", now),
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
  // Nothing can be written to an inotify descriptor: it is open for reading.
  dcfs::BorrowedFd out(STDOUT_FILENO);
  ASSERT_OK_AND_ASSIGN(dcfs::FileDescriptor saved,
                       dcfs::syscalls::dup(out.get()));
  ASSERT_OK_AND_ASSIGN(dcfs::FileDescriptor read_only,
                       dcfs::syscalls::inotify_init1(0));
  ASSERT_THAT(dcfs::syscalls::dup2(read_only, STDOUT_FILENO), IsOk());
  int rc = TestutilProgress("t", 1, "a", 1);
  // The line that could not be written must not follow on the real stdout.
  __fpurge(stdout);
  std::clearerr(stdout);
  ASSERT_THAT(dcfs::syscalls::dup2(saved, STDOUT_FILENO), IsOk());
  EXPECT_EQ(rc, 1);
}

}  // namespace
