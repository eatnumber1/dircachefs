// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the runner's reading of a guest's console (uml_console.h): the
// limit is checked before the console is read, so a console that never ends
// still reaches it; a console that ends by itself is not killed.
#include "test/qemu/uml_console.h"

#include <fcntl.h>
#include <sys/socket.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/functional/any_invocable.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/sysrq_dump.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// The numbers the samplers show: a step of virtual time, the call at which a
// clock stops, the messages and CPU ticks a still guest shows, and the file's
// two words.
constexpr std::uint64_t kStepNs = 10;
constexpr int kLastAdvance = 4;
constexpr std::uint64_t kMessages = 7;
constexpr std::int64_t kCpuTicks = 5;
constexpr std::int64_t kCpuLimit = 3;
constexpr std::uint64_t kFileTime = 5;
constexpr std::uint64_t kFileMessages = 9;
constexpr std::size_t kSecondWord = 8;
constexpr std::size_t kFileBytes = 16;
// The calls of a sampler that sees the clock stop at kLastAdvance: the
// baseline, each advance, and the look that shows nothing new.
constexpr int kAdvancingCalls = 6;
constexpr int kCpuOnlyCalls = 5;
// The calls of a sampler whose clock advances twice: the baseline, two
// advances and the look that shows nothing new.
constexpr int kTwoAdvanceCalls = 4;

// What the loop calls to kill the guest.
struct Killer {
  int count = 0;
  void operator()() { ++count; }
};

// /dev/zero is always readable and never ends: a loop that reads before it
// looks at the limit never returns, and the test is stopped by its timeout.
// With the limit already past, the loop must ask for the dump (which cannot be
// sent here, there is no guest), say why, and kill the guest, having read
// nothing.
TEST(UmlConsoleTest, ALimitPastIsCheckedBeforeAConsoleThatNeverEndsIsRead) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch = {
      .directory = absl::StrCat(::testing::TempDir(), "/no_guest"),
      .limit_at = absl::ZeroDuration()};
  Killer killer;
  StreamUmlConsole(zero, &verdict, &watch, killer);
  EXPECT_TRUE(watch.expired);
  EXPECT_THAT(watch.send_error, HasSubstr("no dump"));
  EXPECT_EQ(killer.count, 1);
}

// The host's view of the guest is said at the limit whether or not the dump
// could be asked for (the guest here is this process).
TEST(UmlConsoleTest, HostProcessesAreSaidEvenWhenTheDumpCouldNotBeAsked) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch = {
      .directory = absl::StrCat(::testing::TempDir(), "/no_guest"),
      .limit_at = absl::ZeroDuration(),
      .kernel_pid = syscalls::getpid()};
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(zero, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_THAT(watch.send_error, HasSubstr("no dump"));
  EXPECT_THAT(
      output,
      AllOf(HasSubstr(absl::StrCat("UML-HOST-PROC pid=", syscalls::getpid())),
            // The root's age is from the runner's own clock.
            ContainsRegex("age_s=[0-9]+\\.[0-9]{2} share=[0-9]")));
}

// A guest past its limit is judged by progress, not by the clock (F4021): a
// console that stays open and silent, a sampler of what the host and the
// kernel's processes show, and a slice of a millisecond, which only sets how
// often the look is taken.
class UmlProgressTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(auto ends,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    console_ = std::move(ends.first);
    guest_end_ = std::move(ends.second);
  }

  // A watch whose limit has passed and whose sampler is `sample`, counting its
  // calls in `calls_`.
  UmlLimitWatch Watch(absl::AnyInvocable<UmlProgress(int)> sample) {
    UmlLimitWatch watch = {
        .directory = absl::StrCat(::testing::TempDir(), "/no_guest"),
        .limit_at = absl::ZeroDuration()};
    watch.slice = absl::Milliseconds(1);
    watch.max_slice = absl::Milliseconds(2);
    watch.sample = [this, sampler = std::move(sample)]() mutable {
      return sampler(calls_++);
    };
    return watch;
  }

  FileDescriptor console_;
  FileDescriptor guest_end_;
  int calls_ = 0;
};

// Virtual time advancing past the limit is a guest that is not stuck: it is
// not killed until it stops, and then it is killed with the three samples
// said.
TEST_F(UmlProgressTest, AGuestWhoseVirtualTimeAdvancesPastItsLimitIsNotKilled) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{
        .time_ns =
            static_cast<uint64_t>(std::min(call, kLastAdvance)) * kStepNs,
        .messages = kMessages,
        .cpu_ticks = kCpuTicks};
  });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  // Looks at 0, 10, 20, 30, 40, then 40 again: six samples, killed on the
  // sixth and not before.
  EXPECT_EQ(calls_, kAdvancingCalls);
  EXPECT_EQ(killer.count, 1);
  EXPECT_TRUE(watch.expired);
  EXPECT_THAT(output, AllOf(HasSubstr("HANG-SUSPECTED"),
                            HasSubstr("virtual_time_ns 40->40 messages 7->7 "
                                      "cpu_ticks 5->5"),
                            Not(HasSubstr("only CPU moved"))));
}

// A guest that shows nothing new across a look is stuck: killed after the
// baseline and one look.
TEST_F(UmlProgressTest, AGuestThatShowsNothingNewAcrossALookIsKilled) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int) {
    return UmlProgress{.time_ns = 1, .messages = 2, .cpu_ticks = kCpuLimit};
  });
  Killer killer;
  StreamUmlConsole(console_, &verdict, &watch, killer);
  EXPECT_EQ(calls_, 2);
  EXPECT_EQ(killer.count, 1);
  EXPECT_TRUE(watch.expired);
}

// Only the CPU of the guest's processes moved: not killed (a long
// computation with the clock still is work), and each such look says so with
// the values, so that a spin left to Bazel's limit leaves a trail.
TEST_F(UmlProgressTest, OnlyCpuMovingIsProgressAndEachLookSaysSo) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{
        .time_ns = 1,
        .messages = 2,
        .cpu_ticks = kCpuLimit + std::min<std::int64_t>(call, kCpuLimit)};
  });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(calls_, kCpuOnlyCalls);
  EXPECT_THAT(output, AllOf(HasSubstr("only CPU moved: virtual_time_ns 1->1 "
                                      "messages 2->2 cpu_ticks 3->4"),
                            HasSubstr("cpu_ticks 5->6")));
}

// On a starved host the guest's processes may get no CPU for a whole look, so
// that nothing moved: that is waiting for a CPU, not a hang. The run-queue wait
// of the tree (its schedstat) tells: a frozen guest whose wait grows is looked
// at again, and is killed only by a look in which nothing moved and nothing
// waited.
TEST_F(UmlProgressTest, AFrozenGuestWhoseWaitForACpuGrowsIsLookedAtAgain) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{.time_ns = 1,
                       .wait_ns = std::min(call, 2) * std::int64_t{kStepNs}};
  });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  // Baseline, two looks that saw it wait, and the look that saw nothing.
  EXPECT_EQ(calls_, kTwoAdvanceCalls);
  EXPECT_EQ(killer.count, 1);
  EXPECT_THAT(output, AllOf(HasSubstr("starved: waited 10 ns for a CPU"),
                            HasSubstr("starved: waited 10 ns"),
                            HasSubstr("HANG-SUSPECTED: no progress")));
}

// A frozen guest that did not wait either is a hang, as it was.
TEST_F(UmlProgressTest, AFrozenGuestThatDidNotWaitForACpuIsAHang) {
  UmlVerdict verdict;
  UmlLimitWatch watch =
      Watch([](int) { return UmlProgress{.time_ns = 1, .wait_ns = kStepNs}; });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(calls_, 2);
  EXPECT_EQ(killer.count, 1);
  EXPECT_THAT(output, Not(HasSubstr("starved")));
}

// A wait that cannot be read (no schedstat) decides nothing: no kill on that
// look, which is said, and the next look.
TEST_F(UmlProgressTest, AnUnreadableWaitIsNotAReasonToKill) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{.time_ns = 1,
                       .wait_ns = call < kCpuLimit
                                      ? std::nullopt
                                      : std::optional<std::int64_t>(0)};
  });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  // Three samples with no wait, one that has it (still no comparison), and the
  // look that shows it did not move.
  EXPECT_EQ(calls_, kCpuLimit + 2);
  EXPECT_EQ(killer.count, 1);
  EXPECT_THAT(output, HasSubstr("cannot tell whether the guest waited for a "
                                "CPU"));
}

// A tt-bound line the target did not declare already fails the run: the
// guest past its limit is ended at once, after the baseline sample and no
// look, though its host still shows progress.
TEST_F(UmlProgressTest, AnUndeclaredTtBoundLinePastTheLimitEndsTheGuestAtOnce) {
  std::string line =
      "tt-bound: spin pid 7: 4000000 syscalls without a step, last nr=21 "
      "ret=-2\n";
  ASSERT_THAT(WriteAll(guest_end_, std::as_bytes(std::span(line))),
              absl_testing::IsOk());
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{.time_ns = static_cast<uint64_t>(call), .messages = 0};
  });
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(killer.count, 1);
  EXPECT_TRUE(watch.expired);
  EXPECT_LE(calls_, 2);
  EXPECT_THAT(output,
              AllOf(HasSubstr("HANG-SUSPECTED"), HasSubstr("tt-bound")));
}

// The same line in a guest declared to spin (--expect-bound) is no reason.
TEST_F(UmlProgressTest, ADeclaredTtBoundLineIsNoReasonToEndTheGuest) {
  std::string line =
      "tt-bound: spin pid 7: 4000000 syscalls without a step, last nr=21 "
      "ret=-2\n";
  ASSERT_THAT(WriteAll(guest_end_, std::as_bytes(std::span(line))),
              absl_testing::IsOk());
  UmlVerdict verdict;
  verdict.ExpectBound("spin");
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{.time_ns = static_cast<uint64_t>(std::min(call, 2))};
  });
  Killer killer;
  StreamUmlConsole(console_, &verdict, &watch, killer);
  EXPECT_EQ(calls_, kTwoAdvanceCalls);
}

// One limit is shared by the boots of a run, and each boot is judged by its
// own progress: a boot that starts after the limit has passed and advances is
// not killed, and one that stops is, each after its own baseline.
TEST_F(UmlProgressTest, EachBootPastTheSharedLimitIsJudgedByItsOwnProgress) {
  UmlVerdict first_verdict;
  UmlLimitWatch first = Watch([](int call) {
    return UmlProgress{.time_ns = static_cast<uint64_t>(std::min(call, 2))};
  });
  Killer first_killer;
  StreamUmlConsole(console_, &first_verdict, &first, first_killer);
  EXPECT_EQ(calls_, kTwoAdvanceCalls);
  EXPECT_EQ(first_killer.count, 1);

  ASSERT_OK_AND_ASSIGN(auto ends,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  UmlVerdict second_verdict;
  UmlLimitWatch second =
      Watch([](int) { return UmlProgress{.time_ns = kFileMessages}; });
  calls_ = 0;
  Killer second_killer;
  StreamUmlConsole(ends.first, &second_verdict, &second, second_killer);
  EXPECT_EQ(calls_, 2);
  EXPECT_EQ(second_killer.count, 1);
}

// What the runner's sampler reads: the host's file of the controller's
// virtual time and message count, and the CPU of the kernel's processes. A
// file that is not there leaves the first two unknown.
TEST(UmlProgressFileTest, ReadsTheHostsFileAndTheCpuOfTheKernelsProcesses) {
  std::string path = absl::StrCat(::testing::TempDir(), "/progress");
  std::string bytes(kFileBytes, '\0');
  bytes[0] = static_cast<char>(kFileTime);
  bytes[kSecondWord] = static_cast<char>(kFileMessages);
  ASSERT_THAT(WriteStringToFile(path, bytes), absl_testing::IsOk());
  UmlProgress got = ReadUmlProgress(path, syscalls::getpid());
  EXPECT_EQ(got.time_ns, kFileTime);
  EXPECT_EQ(got.messages, kFileMessages);
  EXPECT_GE(got.cpu_ticks, 0);
  EXPECT_THAT(got.wait_ns, testing::Optional(testing::Ge(0)));
  UmlProgress missing = ReadUmlProgress(path + ".none", 0);
  EXPECT_FALSE(missing.time_ns.has_value());
  EXPECT_FALSE(missing.messages.has_value());
}

// Bazel's limit comes while the guest still advances: nothing would end it but
// Bazel's kill, with nothing. It ends there as for a hang (the dump is asked
// for, the guest killed) with its own verdict line, the samples of the last
// look and the CPU wait the looks saw. The hard end of this watch is already
// past, so the baseline is the one look before it.
TEST_F(UmlProgressTest, AGuestStillProgressingAtBazelsLimitEndsWithItsLog) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int call) {
    return UmlProgress{.time_ns = static_cast<uint64_t>(call) * kStepNs,
                       .messages = kMessages,
                       .cpu_ticks = kCpuTicks,
                       .wait_ns = call * std::int64_t{kStepNs}};
  });
  watch.bazel_end_at = absl::ZeroDuration();
  watch.starved_ns = kStepNs;
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(calls_, 2);
  EXPECT_EQ(killer.count, 1);
  EXPECT_TRUE(watch.expired);
  EXPECT_TRUE(watch.at_bazel_limit);
  EXPECT_THAT(output, AllOf(HasSubstr("PROGRESSING AT BAZEL'S LIMIT"),
                            HasSubstr("virtual_time_ns 0->10 messages 7->7 "
                                      "cpu_ticks 5->5"),
                            HasSubstr("asking it for its tasks"),
                            HasSubstr("waited 10 ns for a CPU"),
                            Not(HasSubstr("HANG-SUSPECTED"))));
  EXPECT_THAT(watch.send_error, HasSubstr("no dump"));
}

// A guest whose console ends before Bazel's limit is not touched by it.
TEST(UmlConsoleTest, AGuestThatEndsBeforeBazelsLimitIsNotEndedByIt) {
  std::string path = absl::StrCat(::testing::TempDir(), "/console_bazel");
  ASSERT_THAT(WriteStringToFile(path, "[ RUN      ] A.B\n"),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor console, syscalls::open(path, O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch;
  watch.bazel_end_at = absl::InfiniteDuration();
  Killer killer;
  StreamUmlConsole(console, &verdict, &watch, killer);
  EXPECT_FALSE(watch.at_bazel_limit);
  EXPECT_EQ(killer.count, 0);
}

// --expect-hang guests end at their limit as ever: Bazel's limit is no part
// of it.
TEST_F(UmlProgressTest, AnExpectedHangIgnoresBazelsLimit) {
  UmlVerdict verdict;
  UmlLimitWatch watch = Watch([](int) { return UmlProgress{.time_ns = 1}; });
  watch.expected = true;
  watch.bazel_end_at = absl::ZeroDuration();
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(console_, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(calls_, 0);
  EXPECT_FALSE(watch.at_bazel_limit);
  EXPECT_THAT(output,
              AllOf(HasSubstr("as expected"), Not(HasSubstr("BAZEL'S LIMIT"))));
}

// The hard end is Bazel's limit less the dump's read (60 s: 50).
TEST(UmlConsoleTest, BazelsHardEndIsItsLimitLessTheDumpsRead) {
  EXPECT_EQ(BazelEndSeconds("60"), 50);
  EXPECT_EQ(BazelEndSeconds("300"), 245);
  EXPECT_EQ(BazelEndSeconds(""), 3545);
}

// A console that ends by itself ends the loop: its lines are the verdict's,
// the half line at its end too, and no one is killed.
TEST(UmlConsoleTest, AConsoleThatEndsIsNotKilledAndItsLinesAreTheVerdicts) {
  std::string path = absl::StrCat(::testing::TempDir(), "/console");
  ASSERT_THAT(WriteStringToFile(path, "[ RUN      ] A.B\nMEM total=1"),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor console, syscalls::open(path, O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch;
  Killer killer;
  StreamUmlConsole(console, &verdict, &watch, killer);
  EXPECT_FALSE(watch.expired);
  EXPECT_EQ(killer.count, 0);
  EXPECT_THAT(verdict.HangFailureReason(/*require_run=*/true), IsEmpty());
  EXPECT_THAT(verdict.FailureReason(0), Not(HasSubstr("no MEM line")));
}

// A guest past its limit is read for the margin of Bazel's limit less a few
// seconds (a short class's 15 s give 10; the least is 1).
TEST(UmlConsoleTest, TheDumpIsReadForTheMarginLessItsSlack) {
  EXPECT_EQ(DumpReadSeconds("60"), 10);
  EXPECT_EQ(DumpReadSeconds("300"), 55);
  EXPECT_EQ(DumpReadSeconds("3600"), 55);
  EXPECT_EQ(DumpReadSeconds(""), 55);
  EXPECT_EQ(DumpReadSeconds("5"), 1);
}

}  // namespace
}  // namespace dcfs
