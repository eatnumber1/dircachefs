// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// BenchRssBytes (bench/process.h) reads the VmRSS line of /proc/PID/status
// (proc(5): "VmRSS:", then blanks, a number, " kB"): a running process, this
// one, has a resident set above 0. BenchMountOptions writes the daemon's
// flags as mount options. And BenchDcfsProcess::Start ends when the daemon
// does.
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/syscalls.h"
#include "bench/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(BenchRssBytesTest, ThisProcessHasAResidentSet) {
  EXPECT_GT(BenchRssBytes(syscalls::getpid()), 0u);
}

TEST(BenchRssBytesTest, AProcessThatIsNotThereHasNone) {
  // pid_max is below 2^22 (proc(5)); no process has this one.
  EXPECT_EQ(BenchRssBytes(1 << 30), 0u);
}

// The VmRSS line of a status file (proc(5)): the name, a tab and spaces, the
// number, " kB". A line with no number is said so and reads as none.
TEST(BenchRssFromStatusTest, TheNumberIsInKibibytes) {
  EXPECT_EQ(
      BenchRssFromStatus("Name:\tdcfs\nVmRSS:\t  1234 kB\nThreads:\t1\n", 7),
      1234u * 1024);
  EXPECT_EQ(BenchRssFromStatus("VmRSS: 5 kB", 7), 5u * 1024);
}

TEST(BenchRssFromStatusTest, ALineWithNoNumberIsSaidAndReadsAsNone) {
  for (std::string_view status :
       {"VmRSS:\n", "VmRSS:\t kB\n", "VmRSS:\t\n", "VmRSS: many kB\n"}) {
    testing::internal::CaptureStderr();
    EXPECT_EQ(BenchRssFromStatus(status, 7), 0u) << status;
    EXPECT_THAT(testing::internal::GetCapturedStderr(),
                testing::HasSubstr("no number in the VmRSS line of pid 7"))
        << status;
  }
}

TEST(BenchRssFromStatusTest, NoVmRssLineIsNone) {
  EXPECT_EQ(BenchRssFromStatus("Name:\tdcfs\nVmSize:\t10 kB\n", 7), 0u);
  EXPECT_EQ(BenchRssFromStatus("", 7), 0u);
}

TEST(BenchMountOptionsTest, EachFlagIsAnOptionWithoutItsDashes) {
  EXPECT_EQ(BenchMountOptions("/c.db", {}), "foreground,cache_db=/c.db");
  EXPECT_EQ(BenchMountOptions("/c.db", {"--v=1", "mountpoints=a"}),
            "foreground,cache_db=/c.db,v=1,mountpoints=a");
}

// A daemon that cannot be run mounts nothing. Its exit ends the wait, which has
// no limit of time, and it is reaped.
TEST(WaitMountedTest, ADaemonThatExitsFirstIsAnError) {
  BenchDcfsProcess daemon;
  EXPECT_THAT(daemon.Start("/nonexistent/dcfs", "/nonexistent/src",
                           "/nonexistent/db", "/nonexistent/mnt", {}),
              absl_testing::StatusIs(
                  absl::StatusCode::kInternal,
                  testing::HasSubstr("dcfs exited before /nonexistent/mnt")));
  EXPECT_EQ(daemon.pid(), -1);
}

}  // namespace
}  // namespace dcfs
