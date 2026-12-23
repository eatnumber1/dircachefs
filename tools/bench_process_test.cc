// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// BenchRssBytes (bench/process.h) reads the VmRSS line of /proc/PID/status
// (proc(5): "VmRSS:", then blanks, a number, " kB"): a running process, this
// one, has a resident set above 0.
#include "bench/process.h"
#include "dcfs/syscalls.h"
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

}  // namespace
}  // namespace dcfs
