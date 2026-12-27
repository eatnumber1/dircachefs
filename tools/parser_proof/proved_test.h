// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test that is a proof as well: PROVED_TEST, in a *_test.cc that is built
// twice (dcfs/as_caller_test.cc). crux-llvm runs its body once, for every value
// that the Any functions can give; gtest runs it on a fixed grid of values,
// against whatever the test links.

// PROOF is one that gtest does not run: for code that calls nothing which the
// proof has to fake, so that a run has nothing to add. gtest's build compiles
// it all the same.

// Their checks are EXPECT_EQ, EXPECT_TRUE and EXPECT_FALSE alone: crux cannot
// follow gtest's code that prints a failure, so in the proof's build
// (DCFS_PROOF) these three are a check of crux, named by its text, which is
// what a planted mistake is found by. Any other check of gtest that fails ends
// the proof too, but with no name (other_checks in BUILD.bazel). The file's
// ordinary TESTs are compiled into that build too, and never run there.

// SOMETIMES(condition) says that some value makes the condition true, so that
// what is checked is not true of nothing. A run of crux of its own (VACUITY)
// has to find such a value, and so does the native run among its values.
#ifndef TOOLS_PARSER_PROOF_PROVED_TEST_H_
#define TOOLS_PARSER_PROOF_PROVED_TEST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "gtest/gtest.h"

namespace dcfs {

// Any value, or any up to `most`. `name` is a literal, which crux takes as a C
// string.
bool Either(const void *absl_nonnull name);
uint32_t Any32(const void *absl_nonnull name);
uint32_t Any32UpTo(const void *absl_nonnull name, uint32_t most);
uint64_t Any64(const void *absl_nonnull name);

// What the macros are made of.
void Check(bool condition, const void *absl_nonnull what);
void Sometimes(bool condition, const void *absl_nonnull what);
void RunOnManyValues(absl::FunctionRef<void()> body);

#ifdef DCFS_PROOF
// What EXPECT_EQ gives in the proof's build: it takes a message, and drops it.
struct NoMessage {
  template <typename T>
  const NoMessage &operator<<(const T &) const {
    return *this;
  }
};
inline NoMessage Checked(bool condition, const void *absl_nonnull what) {
  Check(condition, what);
  return {};
}
#endif

}  // namespace dcfs

// The body's symbol is the entry point of crux's run (proofs.bzl, `entry`).
#define PROVED_TEST(suite, name)                                             \
  [[gnu::used]] void suite##_##name##_Body() asm("proof_" #suite "_" #name); \
  TEST(suite, name) { ::dcfs::RunOnManyValues(suite##_##name##_Body); }      \
  void suite##_##name##_Body()

#define PROOF(suite, name)                                                   \
  [[gnu::used]] void suite##_##name##_Body() asm("proof_" #suite "_" #name); \
  void suite##_##name##_Body()

#ifdef DCFS_PROOF
#undef EXPECT_EQ
#undef EXPECT_TRUE
#undef EXPECT_FALSE
#define EXPECT_EQ(a, b) ::dcfs::Checked((a) == (b), #a " == " #b)
#define EXPECT_TRUE(condition) ::dcfs::Checked((condition), #condition)
#define EXPECT_FALSE(condition) ::dcfs::Checked(!(condition), "!" #condition)
#endif

#ifndef DCFS_PROOF
#define SOMETIMES(condition) ::dcfs::Sometimes((condition), #condition)
#elif defined(VACUITY)
#define SOMETIMES(condition) \
  ::dcfs::Check(!(condition), "sometimes " #condition)
#else
#define SOMETIMES(condition) static_cast<void>(condition)
#endif

#endif  // TOOLS_PARSER_PROOF_PROVED_TEST_H_
