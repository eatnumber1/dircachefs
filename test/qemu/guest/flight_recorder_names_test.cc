// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reader of the recorder's pid file that `stop` and `flush` use
// (guest/flight_recorder.h, RecordedPid).
#include <optional>

#include "gtest/gtest.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs {
namespace {

constexpr int kPid = 123;

TEST(RecordedPidTest, ThePidAndStartTimeFileGivesThePid) {
  EXPECT_EQ(RecordedPid("123\n98765\n"), std::optional<int>(kPid));
}

TEST(RecordedPidTest, AnOldFileOfOnlyThePidGivesThePid) {
  EXPECT_EQ(RecordedPid("123\n"), std::optional<int>(kPid));
  EXPECT_EQ(RecordedPid("123"), std::optional<int>(kPid));
}

TEST(RecordedPidTest, GarbageGivesNothing) {
  EXPECT_FALSE(RecordedPid("").has_value());
  EXPECT_FALSE(RecordedPid("garbage\n98765\n").has_value());
  EXPECT_FALSE(RecordedPid("\n123\n").has_value());
}

}  // namespace
}  // namespace dcfs
