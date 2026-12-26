// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No kernel timer judges a guest test (docs/rules/style/no-timers.md):
// run-qemu.sh's command line turns off RCU stall warnings (rcu_cpu_stall_
// suppress, rcu_task_stall_timeout in kernel/rcu/), the clocksource watchdog
// (tsc=reliable: arch/x86/kernel/tsc.c); this reads them back on each kernel
// (F4064).
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;

// The contents of `path` without its trailing newline.
absl::StatusOr<std::string> Value(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (!text.ok()) {
    return text.status();
  }
  return std::string(absl::StripTrailingAsciiWhitespace(*text));
}

TEST(GuestClocksTest, RcuStallWarningsAreSuppressed) {
  EXPECT_THAT(Value("/sys/module/rcupdate/parameters/rcu_cpu_stall_suppress"),
              IsOkAndHolds("1"));
}

TEST(GuestClocksTest, TheTasksRcuStallTimeoutIsOff) {
  EXPECT_THAT(Value("/sys/module/rcupdate/parameters/rcu_task_stall_timeout"),
              IsOkAndHolds("0"));
}

TEST(GuestClocksTest, TheTscIsReliable) {
  // The flag has no file of its own: the word on the command line is what
  // tsc_setup reads.
  absl::StatusOr<std::string> cmdline = Value("/proc/cmdline");
  ASSERT_THAT(cmdline, absl_testing::IsOk());
  EXPECT_THAT(absl::StrSplit(*cmdline, ' '), Contains("tsc=reliable"));
}

}  // namespace
}  // namespace dcfs
