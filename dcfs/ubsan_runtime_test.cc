// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the UBSan build (step 7.4): the checks that matter most are
// compiled in, linked with their runtime (the vptr check lives in the C++
// part, ubsan_standalone_cxx) and fatal (-fno-sanitize-recover=all), so a
// report fails the test. Only built under --config=ubsan (see BUILD.bazel).
#include <climits>
#include <cstddef>
#include <cstring>

#include "gtest/gtest.h"

namespace {

// Keeps the compiler from folding the undefined operation away.
template <typename T>
void Escape(T *p) {
  asm volatile("" : : "g"(p) : "memory");
}

[[gnu::noinline]] int AddOne(int x) { return x + 1; }

// The load is through a misaligned int*; out of line so it is not folded.
[[gnu::noinline]] int LoadInt(const std::byte *p) {
  return *reinterpret_cast<const int *>(p);
}

struct Base {
  Base() = default;
  Base(const Base &) = default;
  Base &operator=(const Base &) = default;
  Base(Base &&) = default;
  Base &operator=(Base &&) = default;
  virtual ~Base() = default;
  virtual int Id() const { return 1; }
};
struct Derived : Base {
  int Id() const override { return 2; }
  int extra = 0;
};

[[gnu::noinline]] int CallThroughDerived(Base *b) {
  return static_cast<Derived *>(b)->extra;
}

TEST(UbsanRuntimeTest, ReportsSignedIntegerOverflow) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        int x = INT_MAX;
        Escape(&x);
        int y = AddOne(x);
        Escape(&y);
      },
      "runtime error: signed integer overflow");
}

TEST(UbsanRuntimeTest, ReportsMisalignedLoad) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        alignas(8) std::byte buf[16] = {};
        const std::byte *p = buf + 1;
        Escape(&p);
        int v = LoadInt(p);
        Escape(&v);
      },
      "runtime error: load of misaligned address");
}

TEST(UbsanRuntimeTest, ReportsVptrMisuse) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        Base b;
        Base *p = &b;
        Escape(&p);
        int v = CallThroughDerived(p);
        Escape(&v);
      },
      "runtime error: downcast of address .* which does not point to an "
      "object of type 'Derived'");
}

}  // namespace
