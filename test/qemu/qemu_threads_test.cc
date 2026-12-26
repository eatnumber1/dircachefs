// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the record of QEMU's threads at a guest's limit
// (qemu_threads.h), over a fake /proc tree.
#include "test/qemu/qemu_threads.h"

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::Optional;

constexpr pid_t kQemu = 40;
constexpr pid_t kVcpu = 41;
constexpr pid_t kIo = 42;

TEST(IsVcpuThreadTest, OnlyQemusVcpuNamesAre) {
  EXPECT_TRUE(IsVcpuThread("CPU 0/TCG"));
  EXPECT_TRUE(IsVcpuThread("CPU 3/KVM"));
  EXPECT_FALSE(IsVcpuThread("qemu-system-x86"));
  EXPECT_FALSE(IsVcpuThread("IO mon_iothread"));
  EXPECT_FALSE(IsVcpuThread("CPU"));
  EXPECT_FALSE(IsVcpuThread("CPU x/TCG"));
}

TEST(LastGuestStampTest, IsTheLastStampedLinesSeconds) {
  EXPECT_THAT(LastGuestStamp("[    1.500000] a\nplain\n[   12.250000] b\nx\n"),
              Optional(12.25));
  EXPECT_THAT(LastGuestStamp("[    1.5] a\n^_^_[  3.0] b\n"), Optional(3.0));
  EXPECT_EQ(LastGuestStamp("no stamps\n[x] y\n"), std::nullopt);
  EXPECT_EQ(LastGuestStamp(""), std::nullopt);
}

TEST(WithoutKernelStampTest, DropsOnlyAStampAtTheStart) {
  EXPECT_EQ(WithoutKernelStamp("[   48.738462] sysrq: Show State"),
            "sysrq: Show State");
  EXPECT_EQ(WithoutKernelStamp("sysrq: Show State"), "sysrq: Show State");
  EXPECT_EQ(WithoutKernelStamp("[x] y"), "[x] y");
  EXPECT_EQ(WithoutKernelStamp("[ 1.5"), "[ 1.5");
}

// A fake /proc/PID/task/TID: a stat line (name with a space and a bracket, as
// QEMU's may) with utime and stime, and a schedstat.
void MakeThread(std::string_view proc, pid_t tid, std::string_view comm,
                std::string_view state, std::string_view schedstat) {
  std::string dir = absl::StrCat(proc, "/", kQemu, "/task/", tid);
  // Made again for a second sample: the directory may be there.
  MakeDirectory(dir).IgnoreError();
  ASSERT_THAT(WriteStringToFile(
                  absl::StrCat(dir, "/stat"),
                  absl::StrCat(tid, " (", comm, ") ", state,
                               " 1 1 1 0 -1 4194304 0 0 0 0 700 25 0 0 20 0 "
                               "2 0 5 1000 100 1844 1 2 3\n")),
              IsOk());
  if (!schedstat.empty()) {
    ASSERT_THAT(WriteStringToFile(absl::StrCat(dir, "/schedstat"), schedstat),
                IsOk());
  }
}

class QemuThreadsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(proc_,
                         MakeTempDirectory(testing::TempDir(), "qthreads"));
    ASSERT_THAT(MakeDirectory(absl::StrCat(proc_, "/", kQemu)), IsOk());
    ASSERT_THAT(MakeDirectory(absl::StrCat(proc_, "/", kQemu, "/task")),
                IsOk());
  }
  void TearDown() override { RemoveAll(proc_); }
  std::string proc_;
};

TEST_F(QemuThreadsTest, ReadsEachThreadsStateTimesAndSchedstat) {
  MakeThread(proc_, kVcpu, "CPU 0/TCG", "R", "5000000000 300 7\n");
  MakeThread(proc_, kIo, "IO (mon)", "S", "");
  ASSERT_OK_AND_ASSIGN(std::vector<QemuThread> threads,
                       ReadQemuThreads(proc_, kQemu));
  ASSERT_EQ(threads.size(), 2u);
  EXPECT_EQ(threads[0].tid, kVcpu);
  EXPECT_EQ(threads[0].comm, "CPU 0/TCG");
  EXPECT_EQ(threads[0].state, 'R');
  EXPECT_THAT(threads[0].utime_ticks, Optional(700));
  EXPECT_THAT(threads[0].stime_ticks, Optional(25));
  EXPECT_THAT(threads[0].run_ns, Optional(5000000000));
  EXPECT_THAT(threads[0].wait_ns, Optional(300));
  EXPECT_THAT(threads[0].slices, Optional(7));
  EXPECT_EQ(threads[1].comm, "IO (mon)");
  EXPECT_EQ(threads[1].state, 'S');
  EXPECT_EQ(threads[1].run_ns, std::nullopt);
}

TEST_F(QemuThreadsTest, AProcessThatHasGoneIsAnError) {
  EXPECT_FALSE(ReadQemuThreads(proc_, kQemu + 1).ok());
}

TEST_F(QemuThreadsTest, TheLinesMarkTheVcpuAndShowTheGrowthOfItsWait) {
  MakeThread(proc_, kVcpu, "CPU 0/TCG", "R", "5000 300 7\n");
  MakeThread(proc_, kIo, "worker", "S", "10 0 1\n");
  ASSERT_OK_AND_ASSIGN(std::vector<QemuThread> first,
                       ReadQemuThreads(proc_, kQemu));
  MakeThread(proc_, kVcpu, "CPU 0/TCG", "R", "5900 1300 9\n");
  ASSERT_OK_AND_ASSIGN(std::vector<QemuThread> second,
                       ReadQemuThreads(proc_, kQemu));
  EXPECT_THAT(
      QemuThreadLines(1, absl::Seconds(35.5), 12.5, first, nullptr),
      ElementsAre(
          "QEMU-THREADS sample=1 host_wall_s=35.50 guest_stamp_s=12.50",
          "QEMU-THREADS sample=1 tid=41 comm=\"CPU 0/TCG\" vcpu=yes state=R "
          "utime=700 stime=25 run_ns=5000 wait_ns=300 slices=7",
          "QEMU-THREADS sample=1 tid=42 comm=\"worker\" vcpu=no state=S "
          "utime=700 stime=25 run_ns=10 wait_ns=0 slices=1"));
  EXPECT_THAT(
      QemuThreadLines(2, absl::Seconds(40), std::nullopt, second, &first),
      ElementsAre(
          "QEMU-THREADS sample=2 host_wall_s=40.00 guest_stamp_s=?",
          "QEMU-THREADS sample=2 tid=41 comm=\"CPU 0/TCG\" vcpu=yes state=R "
          "utime=700 stime=25 run_ns=5900 wait_ns=1300 slices=9 "
          "d_cpu_ticks=0 d_run_ns=900 d_wait_ns=1000",
          "QEMU-THREADS sample=2 tid=42 comm=\"worker\" vcpu=no state=S "
          "utime=700 stime=25 run_ns=10 wait_ns=0 slices=1 "
          "d_cpu_ticks=0 d_run_ns=0 d_wait_ns=0"));
}

}  // namespace
}  // namespace dcfs
