// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The sanitizer builds check the bounds of a std::span (libc++'s hardening,
// _LIBCPP_HARDENING_MODE in .bazelrc). A read past a span that stays inside the
// buffer it views is one that no sanitizer reports. Only built under
// --config=asan, --config=ubsan and --config=msan (see BUILD.bazel). The check
// is a trap, which the sanitizer reports with a stack (handle_sigill=1).
#include <array>
#include <cstddef>
#include <span>

#include "absl/base/nullability.h"
#include "gtest/gtest.h"

namespace {

constexpr size_t kBufferBytes = 16;
constexpr size_t kViewedBytes = 8;

// Keeps the compiler from dropping the read.
template <typename T>
void Escape(T *absl_nonnull p) {
  asm volatile("" : : "g"(p) : "memory");
}

// Out of line, so the compiler cannot see the span's size.
[[gnu::noinline]] std::byte ByteAt(std::span<const std::byte> bytes,
                                   size_t index) {
  return bytes[index];
}
[[gnu::noinline]] size_t SizeOfFirst(std::span<const std::byte> bytes,
                                     size_t count) {
  return bytes.first(count).size();
}

class SanitizerHardeningTest : public testing::Test {
 protected:
  std::span<const std::byte> Viewed() const {
    return std::span<const std::byte>(buffer_).first(kViewedBytes);
  }

 private:
  std::array<std::byte, kBufferBytes> buffer_ = {};
};

TEST_F(SanitizerHardeningTest, AReadPastASpanInsideItsBufferDies) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        std::byte read = ByteAt(Viewed(), kViewedBytes);
        Escape(&read);
      },
      "Sanitizer: ILL");
}

TEST_F(SanitizerHardeningTest, APrefixLongerThanItsSpanDies) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        size_t size = SizeOfFirst(Viewed(), kViewedBytes + 1);
        Escape(&size);
      },
      "Sanitizer: ILL");
}

}  // namespace
