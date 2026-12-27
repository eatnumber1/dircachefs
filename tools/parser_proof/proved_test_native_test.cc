// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A native run of a PROVED_TEST fails when its body does. Each case runs in a
// child, as the failure would be this test's own.
#include <cstdint>
#include <cstdlib>

#include "absl/functional/function_ref.h"
#include "absl/strings/str_format.h"
#include "gtest/gtest.h"
#include "tools/parser_proof/proved_test.h"

namespace dcfs {
namespace {

using ::testing::ExitedWithCode;

constexpr int kFailed = 3;
constexpr int kPassed = 4;

// A body that counts its runs.
class CountedBody {
 public:
  explicit CountedBody(absl::FunctionRef<void()> body) : body_(body) {}
  void operator()() {
    ++runs_;
    body_();
  }
  int runs() const { return runs_; }

 private:
  absl::FunctionRef<void()> body_;
  int runs_ = 0;
};

// Runs `body` as a PROVED_TEST does, says how often it ran, and exits.
[[noreturn]] void RunAndExit(absl::FunctionRef<void()> body) {
  CountedBody counted(body);
  RunOnManyValues(counted);
  absl::FPrintF(stderr, "runs: %d\n", counted.runs());
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the child has one thread.
  std::exit(testing::Test::HasFailure() ? kFailed : kPassed);
}

constexpr char kAllRuns[] = "runs: 2197\n";

// gtest's EXPECT_EXIT expands to an unbraced if.
// NOLINTBEGIN(readability-inconsistent-ifelse-braces)

TEST(ProvedTestNativeDeathTest, ABodyThatHoldsPassesAfterAllRuns) {
  EXPECT_EXIT(RunAndExit([] {
                uint32_t value = Any32("value");
                EXPECT_EQ(value, value);
                SOMETIMES(value == 0);
              }),
              ExitedWithCode(kPassed), kAllRuns);
}

TEST(ProvedTestNativeDeathTest, TheFirstWrongValueEndsTheRun) {
  // The first run asks for 0, the second for 1.
  EXPECT_EXIT(RunAndExit([] { EXPECT_EQ(Any32("value"), 0U); }),
              ExitedWithCode(kFailed), "runs: 2\n");
}

TEST(ProvedTestNativeDeathTest, WhatIsNeverTrueFails) {
  EXPECT_EXIT(RunAndExit([] { SOMETIMES(Any32UpTo("value", 1) == 2); }),
              ExitedWithCode(kFailed), kAllRuns);
}

TEST(ProvedTestNativeDeathTest, MoreValuesThanTheGridIsForFail) {
  EXPECT_EXIT(RunAndExit([] {
                for (int i = 0; i < 13; ++i) Any64("one of 13");
              }),
              ExitedWithCode(kPassed), kAllRuns);
  EXPECT_EXIT(RunAndExit([] {
                for (int i = 0; i < 14; ++i) Any64("one of 14");
              }),
              ExitedWithCode(kFailed), "runs: 1\n");
}
// NOLINTEND(readability-inconsistent-ifelse-braces)

}  // namespace
}  // namespace dcfs
