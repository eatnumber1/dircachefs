// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the ASan build (step 7.1, review): the sanitizer's C++
// runtime is linked, so ASan reports the C++-only errors. Only built under
// --config=asan (see BUILD.bazel).
#include <cstdlib>

#include "gtest/gtest.h"

namespace {

// Keeps the compiler from pairing (and dropping) the new and the delete.
void Escape(void *p) { asm volatile("" : : "g"(p) : "memory"); }

constexpr int kArrayLength = 4;

// Out of line, so the compiler cannot see the mismatch (-Wmismatched-new-
// delete) or pair the calls.
[[gnu::noinline]] int *NewArray() { return new int[kArrayLength]; }
[[gnu::noinline]] void DeleteScalar(const int *p) { delete p; }

TEST(AsanRuntimeTest, ReportsNewArrayDeletedAsScalar) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        int *p = NewArray();
        Escape(p);
        DeleteScalar(p);
      },
      "alloc-dealloc-mismatch");
}

TEST(AsanRuntimeTest, ReportsMallocFreedWithDelete) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(
      {
        void *p = malloc(16);
        Escape(p);
        delete static_cast<char *>(p);
      },
      "alloc-dealloc-mismatch");
}

}  // namespace
