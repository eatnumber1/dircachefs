// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What UML's `time-travel` does with a guest that waits for a disk (row
// F1503). Each round starts a direct read of 4 MiB (a request to the ubd I/O
// thread, a host thread) and, at once, sleeps one second on CLOCK_MONOTONIC:
// does a process in I/O wait hold the clock, or does it jump to the timer?
// The verdict holds either way (every round ends, the read returns its bytes,
// the sleep lasted a second of guest time); the answer is the TT- lines. Host
// time is the time-stamp counter, which no kernel moves; its rate is measured
// over a busy interval, where the guest never idles and does not jump.
// Run: bazel test //test/qemu:time_travel_iowait_test_uml
//      --test_arg=--time-travel --test_output=all
#include <bits/time.h>
#include <fcntl.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr size_t kBytes = size_t{4} << 20;
constexpr size_t kAlignment = 4096;
constexpr int kRounds = 20;
constexpr size_t kPatternPeriod = 251;
constexpr int64_t kNsPerSecond = 1'000'000'000;
constexpr double kNsPerMs = 1e6;
constexpr double kMsPerSecond = 1e3;
constexpr double kNsPerSecondDouble = 1e9;
constexpr time_t kLongSleepSeconds = 30;
constexpr int64_t kCalibrationNs = 300'000'000;

struct Stamp {
  int64_t guest_ns;  // CLOCK_MONOTONIC
  uint64_t ticks;    // the time-stamp counter, host time
};

Stamp Now() {
  absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_MONOTONIC);
  int64_t guest_ns = 0;
  if (now.ok()) guest_ns = (now->tv_sec * kNsPerSecond) + now->tv_nsec;
  return {.guest_ns = guest_ns, .ticks = __builtin_ia32_rdtsc()};
}

double GuestMs(const Stamp &from, const Stamp &to) {
  return static_cast<double>(to.guest_ns - from.guest_ns) / kNsPerMs;
}

struct Free {
  void operator()(void *pointer) const { std::free(pointer); }
};

std::string DataPath() {
  return absl::StrCat(absl::StripSuffix(::testing::TempDir(), "/"),
                      "/time_travel_data");
}

// Host ticks per host second: a guest-time interval of a third of a second in
// which another thread runs, so the guest never idles and a time-travelling
// guest's clock follows the host's.
absl::StatusOr<double> TicksPerSecond() {
  std::atomic<bool> stop{false};
  std::thread busy([&stop] {
    while (!stop.load(std::memory_order_relaxed)) {
    }
  });
  Stamp from = Now();
  absl::Status slept =
      syscalls::nanosleep({.tv_sec = 0, .tv_nsec = kCalibrationNs});
  Stamp to = Now();
  stop = true;
  busy.join();
  if (!slept.ok()) return slept;
  return static_cast<double>(to.ticks - from.ticks) /
         (static_cast<double>(to.guest_ns - from.guest_ns) /
          kNsPerSecondDouble);
}

// One round's read, run on its own thread; `finished` ranks it against the
// timer.
struct Read {
  const FileDescriptor *file;
  std::byte *buffer;
  std::atomic<int> *finished;
  size_t bytes = 0;
  int rank = 0;
  Stamp end{};
};

void ReadOnce(Read *read) {
  absl::StatusOr<size_t> got =
      backing::Pread(*read->file, read->buffer, kBytes, 0);
  read->end = Now();
  read->rank = ++*read->finished;
  read->bytes = got.ok() ? *got : 0;
}

class TimeTravelIowaitTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(double rate, TicksPerSecond());
    ticks_per_second_ = rate;
    std::printf("TT-CALIBRATION ticks_per_host_second=%.0f\n", rate);
    // A file of a few megabytes written straight to the disk, so that reading
    // it back in a round is a request to the disk and not a hit in the page
    // cache.
    buffer_.reset(
        static_cast<std::byte *>(std::aligned_alloc(kAlignment, kBytes)));
    ASSERT_NE(buffer_, nullptr);
    for (size_t index = 0; index < kBytes; ++index) {
      buffer_.get()[index] = static_cast<std::byte>(index % kPatternPeriod);
    }
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        syscalls::open(DataPath(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT,
                       0644));
    ASSERT_OK_AND_ASSIGN(size_t written,
                         backing::Pwrite(file, buffer_.get(), kBytes, 0));
    ASSERT_EQ(written, kBytes);
    ASSERT_THAT(backing::Fsync(file), IsOk());
  }

  double HostMs(const Stamp &from, const Stamp &to) const {
    return static_cast<double>(to.ticks - from.ticks) / ticks_per_second_ *
           kMsPerSecond;
  }

  double ticks_per_second_ = 0;
  std::unique_ptr<std::byte, Free> buffer_;
};

struct Round {
  absl::Status slept;
  size_t bytes = 0;
  int read_rank = 0;
  int timer_rank = 0;
  Stamp start{};
  Stamp read_end{};
  Stamp timer_end{};
};

absl::StatusOr<Round> RunRound(std::byte *buffer) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(DataPath(), O_RDONLY | O_DIRECT));
  std::atomic<int> finished{0};
  Read read{.file = &file, .buffer = buffer, .finished = &finished};
  Round round;
  round.start = Now();
  std::thread reader(ReadOnce, &read);
  round.slept = syscalls::nanosleep({.tv_sec = 1, .tv_nsec = 0});
  round.timer_end = Now();
  round.timer_rank = ++finished;
  reader.join();
  round.bytes = read.bytes;
  round.read_rank = read.rank;
  round.read_end = read.end;
  return round;
}

TEST_F(TimeTravelIowaitTest, ADirectReadRacedAgainstAOneSecondTimer) {
  int read_first = 0;
  int timer_first = 0;
  Stamp run_start = Now();
  for (int index = 1; index <= kRounds; ++index) {
    ASSERT_OK_AND_ASSIGN(Round round, RunRound(buffer_.get()));
    ASSERT_THAT(round.slept, IsOk());
    EXPECT_EQ(round.bytes, kBytes);
    EXPECT_GE(GuestMs(round.start, round.timer_end), kMsPerSecond);
    // The ranks are 1 and 2 in some order.
    EXPECT_EQ(round.read_rank + round.timer_rank, 3);
    if (round.read_rank == 1) {
      ++read_first;
    } else {
      ++timer_first;
    }
    std::printf(
        "TT-ROUND %d first=%s read_guest_ms=%.1f read_host_ms=%.1f "
        "timer_guest_ms=%.1f timer_host_ms=%.1f\n",
        index, round.read_rank == 1 ? "read" : "timer",
        GuestMs(round.start, round.read_end),
        HostMs(round.start, round.read_end),
        GuestMs(round.start, round.timer_end),
        HostMs(round.start, round.timer_end));
  }
  Stamp run_end = Now();
  std::printf(
      "TT-SUMMARY rounds=%d read_first=%d timer_first=%d guest_s=%.1f "
      "host_s=%.1f\n",
      kRounds, read_first, timer_first,
      GuestMs(run_start, run_end) / kMsPerSecond,
      HostMs(run_start, run_end) / kMsPerSecond);
}

TEST_F(TimeTravelIowaitTest, AThirtySecondSleepAndWhatItCostsOnTheHost) {
  Stamp start = Now();
  ASSERT_THAT(syscalls::nanosleep({.tv_sec = kLongSleepSeconds, .tv_nsec = 0}),
              IsOk());
  Stamp end = Now();
  EXPECT_GE(GuestMs(start, end), kLongSleepSeconds * kMsPerSecond);
  std::printf("TT-SLEEP guest_s=%.1f host_s=%.3f\n",
              GuestMs(start, end) / kMsPerSecond,
              HostMs(start, end) / kMsPerSecond);
}

}  // namespace
}  // namespace dcfs
