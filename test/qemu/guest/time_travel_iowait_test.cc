// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What UML's `time-travel` does with a guest that waits (row F1503). Host
// time is the time-stamp counter, which no kernel moves, at a rate measured
// over a busy interval. A 30 s sleep must cost few timer interrupts (a
// background process keeps the tick alive); a 4 MiB and a 1 GiB direct read,
// each raced against a one-second sleep, are reported (TT- lines), not
// asserted: the clock jumps while the I/O thread still reads, so no order
// holds. The target (qemu_cc_test's time_travel) boots the guest with
// `time-travel` and passes `--time-travel` here: without the word the test
// fails; without the argument it skips.
#include <bits/time.h>
#include <fcntl.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr size_t kBytes = size_t{4} << 20;
constexpr size_t kAlignment = 4096;
constexpr int kRounds = 20;
constexpr size_t kSlowChunk = size_t{64} << 20;
constexpr size_t kSlowChunks = 16;
constexpr size_t kPatternPeriod = 251;
constexpr int64_t kNsPerSecond = 1'000'000'000;
constexpr double kNsPerMs = 1e6;
constexpr double kMsPerSecond = 1e3;
constexpr double kNsPerSecondDouble = 1e9;
constexpr time_t kLongSleepSeconds = 30;
constexpr int64_t kCalibrationNs = 300'000'000;
// An idle guest takes about one timer interrupt a guest second (28 and 29
// were counted); with a background process waking it a hundred times a second
// it takes 50 to 100 a second, 1,500 to 2,900 over the sleep.
constexpr int64_t kMaxSleepInterrupts = 300;

struct Stamp {
  int64_t guest_ns = 0;  // CLOCK_MONOTONIC
  uint64_t ticks = 0;    // the time-stamp counter, host time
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
  const FileDescriptor *file = nullptr;
  std::byte *buffer = nullptr;
  size_t chunk = 0;
  size_t chunks = 0;
  std::atomic<int> *finished = nullptr;
  size_t bytes = 0;
  int rank = 0;
  Stamp end{};
};

void ReadOnce(Read *read) {
  // The chunks are read one after the other, as one long read.
  size_t total = 0;
  for (size_t index = 0; index < read->chunks; ++index) {
    absl::StatusOr<size_t> got =
        BackingPread(*read->file, read->buffer, read->chunk,
                     static_cast<off_t>(index * read->chunk));
    if (!got.ok()) break;
    total += *got;
  }
  read->end = Now();
  read->rank = ++*read->finished;
  read->bytes = total;
}

// The hr timer's interrupt count in /proc/interrupts (UML's tick and timers);
// an error when the file or the line is missing, so a renamed irq action fails
// the test instead of counting nothing.
absl::StatusOr<int64_t> TimerInterrupts() {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile("/proc/interrupts"));
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (!absl::StrContains(line, "hr timer")) continue;
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    int64_t count = 0;
    if (fields.size() > 1 && absl::SimpleAtoi(fields[1], &count)) return count;
    return absl::InternalError(absl::StrCat("unreadable irq line: ", line));
  }
  return absl::NotFoundError("no 'hr timer' line in /proc/interrupts");
}

// Whether the target was built for time travel (qemu_cc_test's time_travel
// passes `--time-travel` to the test): then a guest without the word is a
// failure, not a skip.
bool built_for_time_travel = false;

class TimeTravelIowaitTest : public ::testing::Test {
 public:
  double HostMs(const Stamp &from, const Stamp &to) const {
    return static_cast<double>(to.ticks - from.ticks) / ticks_per_second_ *
           kMsPerSecond;
  }

 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string cmdline, ReadProcFile("/proc/cmdline"));
    if (!absl::StrContains(cmdline, "time-travel")) {
      if (!built_for_time_travel) GTEST_SKIP() << "not a time-travel target";
      FAIL() << "built for time travel, but /proc/cmdline has no time-travel";
    }
    ASSERT_OK_AND_ASSIGN(double rate, TicksPerSecond());
    ticks_per_second_ = rate;
    absl::PrintF("TT-CALIBRATION ticks_per_host_second=%.0f\n", rate);
    // A file of a few megabytes written straight to the disk, so that reading
    // it back in a round is a request to the disk and not a hit in the page
    // cache.
    buffer_.reset(
        static_cast<std::byte *>(std::aligned_alloc(kAlignment, kBytes)));
    ASSERT_NE(buffer_, nullptr);
    std::span<std::byte> bytes = SpanOf(buffer_.get(), kBytes);
    for (size_t index = 0; index < kBytes; ++index) {
      bytes[index] = static_cast<std::byte>(index % kPatternPeriod);
    }
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        syscalls::open(DataPath(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT,
                       0644));
    ASSERT_OK_AND_ASSIGN(size_t written,
                         BackingPwrite(file, buffer_.get(), kBytes, 0));
    ASSERT_EQ(written, kBytes);
    ASSERT_THAT(BackingFsync(file), IsOk());
  }

  double ticks_per_second_ = 0.0;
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

absl::StatusOr<Round> RunRound(const std::string &path, std::byte *buffer,
                               size_t chunk, size_t chunks) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(path, O_RDONLY | O_DIRECT));
  std::atomic<int> finished{0};
  Read read{.file = &file,
            .buffer = buffer,
            .chunk = chunk,
            .chunks = chunks,
            .finished = &finished};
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

// `rounds` races of a read of `chunks` times `chunk` bytes of `path` against
// a one-second sleep; prints each and how many the read won.
void RaceRounds(std::string_view name, const std::string &path,
                std::byte *buffer, size_t chunk, size_t chunks,
                const TimeTravelIowaitTest &test) {
  int read_first = 0;
  int timer_first = 0;
  Stamp run_start = Now();
  for (int index = 1; index <= kRounds; ++index) {
    ASSERT_OK_AND_ASSIGN(Round round, RunRound(path, buffer, chunk, chunks));
    ASSERT_THAT(round.slept, IsOk());
    EXPECT_EQ(round.bytes, chunk * chunks);
    EXPECT_GE(GuestMs(round.start, round.timer_end), kMsPerSecond);
    // The ranks are 1 and 2 in some order.
    EXPECT_EQ(round.read_rank + round.timer_rank, 3);
    if (round.read_rank == 1) {
      ++read_first;
    } else {
      ++timer_first;
    }
    absl::PrintF(
        "TT-ROUND %s %d first=%s read_guest_ms=%.1f read_host_ms=%.1f "
        "timer_guest_ms=%.1f timer_host_ms=%.1f\n",
        name, index, round.read_rank == 1 ? "read" : "timer",
        GuestMs(round.start, round.read_end),
        test.HostMs(round.start, round.read_end),
        GuestMs(round.start, round.timer_end),
        test.HostMs(round.start, round.timer_end));
  }
  Stamp run_end = Now();
  absl::PrintF(
      "TT-SUMMARY %s rounds=%d read_first=%d timer_first=%d guest_s=%.1f "
      "host_s=%.1f\n",
      name, kRounds, read_first, timer_first,
      GuestMs(run_start, run_end) / kMsPerSecond,
      test.HostMs(run_start, run_end) / kMsPerSecond);
}

TEST_F(TimeTravelIowaitTest, ADirectReadRacedAgainstAOneSecondTimer) {
  RaceRounds("small", DataPath(), buffer_.get(), kBytes, 1, *this);
}

// A read that takes the host longer than a guest second costs it: a gibibyte
// in 64 MiB direct reads, written first.
TEST_F(TimeTravelIowaitTest, ASlowReadRacedAgainstAOneSecondTimer) {
  std::unique_ptr<std::byte, Free> big(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kSlowChunk)));
  ASSERT_NE(big, nullptr);
  std::string path = absl::StrCat(DataPath(), "_slow");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC | O_DIRECT, 0644));
  for (size_t index = 0; index < kSlowChunks; ++index) {
    ASSERT_OK_AND_ASSIGN(size_t written,
                         BackingPwrite(file, big.get(), kSlowChunk,
                                       static_cast<off_t>(index * kSlowChunk)));
    ASSERT_EQ(written, kSlowChunk);
  }
  ASSERT_THAT(BackingFsync(file), IsOk());
  RaceRounds("slow", path, big.get(), kSlowChunk, kSlowChunks, *this);
}

// The guest idles for thirty seconds of its own clock: the clock jumps from
// timer to timer, so few timers fire. Counted in interrupts, not in host time,
// which depends on the machine.
TEST_F(TimeTravelIowaitTest, AThirtySecondSleepCostsFewTimerInterrupts) {
  ASSERT_OK_AND_ASSIGN(int64_t before, TimerInterrupts());
  Stamp start = Now();
  ASSERT_THAT(syscalls::nanosleep({.tv_sec = kLongSleepSeconds, .tv_nsec = 0}),
              IsOk());
  Stamp end = Now();
  ASSERT_OK_AND_ASSIGN(int64_t after, TimerInterrupts());
  int64_t interrupts = after - before;
  absl::PrintF("TT-SLEEP guest_s=%.1f host_s=%.3f timer_interrupts=%d\n",
               GuestMs(start, end) / kMsPerSecond,
               HostMs(start, end) / kMsPerSecond, interrupts);
  EXPECT_GE(GuestMs(start, end), kLongSleepSeconds * kMsPerSecond);
  EXPECT_LT(interrupts, kMaxSleepInterrupts);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (argument == "--time-travel") {
      dcfs::built_for_time_travel = true;
    }
  }
  return RUN_ALL_TESTS();
}
