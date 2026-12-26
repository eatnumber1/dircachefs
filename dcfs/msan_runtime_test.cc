// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the MSan build (F4000): the process is instrumented from the
// program to the C++ library. Only built under --config=msan (BUILD.bazel).
#include <sanitizer/msan_interface.h>
#include <sys/wait.h>

#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

constexpr size_t kSize = 64;
constexpr size_t kRoomFactor = 4;
constexpr int kFill = 7;
constexpr int kBranchTaken = 3;
// The exitcode of .bazelrc's MSAN_OPTIONS.
constexpr int kMsanExitCode = 77;

// __msan_test_shadow: -1 when every byte of the range is initialised, else the
// offset of the first one that is not.
TEST(MsanRuntimeTest, MallocIsUninitialisedAndCallocIsNot) {
  void *raw = malloc(kSize);
  EXPECT_EQ(__msan_test_shadow(raw, kSize), 0);
  free(raw);
  void *zeroed = calloc(1, kSize);
  EXPECT_EQ(__msan_test_shadow(zeroed, kSize), -1);
  free(zeroed);
}

// Memory the C++ library wrote is initialised only if the library is
// instrumented: with the toolchain's libc++ the bytes of the string and of the
// vector's elements, written by uninstrumented code, would stay poisoned.
TEST(MsanRuntimeTest, TheCxxLibraryIsInstrumented) {
  std::string text(kSize, 'a');
  EXPECT_EQ(__msan_test_shadow(text.data(), text.size()), -1);
  std::vector<int> numbers(kSize, kFill);
  EXPECT_EQ(__msan_test_shadow(numbers.data(), numbers.size() * sizeof(int)),
            -1);
  numbers.reserve(kSize * kRoomFactor);
  // The reserved room past the end was never written.
  std::span<int> past_the_end =
      dcfs::SpanOf(numbers.data(), numbers.capacity()).subspan(numbers.size());
  EXPECT_NE(__msan_test_shadow(past_the_end.data(), sizeof(int)), -1);
}

// A child that reports and then leaves by _exit(0) fails its test: with
// halt_on_error=0 a report would fail a process only at exit(), and a child
// that ends by _exit or a signal (bedrock/testonly/process.cc) would pass. A
// report ends the process at once, with the runtime's exit code.
TEST(MsanRuntimeTest, AReportEndsAChildThatWouldLeaveByExit) {
  auto pid = dcfs::syscalls::fork();
  ASSERT_THAT(pid, ::absl_testing::IsOk());
  if (*pid == 0) {
    int *value = static_cast<int *>(malloc(sizeof(int)));
    if (*value != 0) dcfs::syscalls::_exit(kBranchTaken);
    dcfs::syscalls::_exit(0);
  }
  int status = 0;
  ASSERT_THAT(dcfs::syscalls::waitpid(*pid, &status, 0),
              ::absl_testing::IsOk());
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), kMsanExitCode);
}

}  // namespace
