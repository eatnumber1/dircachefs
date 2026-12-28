// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions of libc and libc++ that read or order bytes, as plain loops,
// for the proofs of code that splits, compares and sorts names: crux-llvm has
// no memcmp and no bcmp, and the memchr of stubs.cc, for which these are linked
// last (bitcode.bzl), says any byte that is `c`, not the first.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).

using Byte = unsigned char;

void *absl_nullable FirstByte(const Byte *absl_nonnull bytes, int c,
                              size_t n) __asm__("memchr");
void *absl_nullable FirstByte(const Byte *absl_nonnull bytes, int c, size_t n) {
  std::span<const Byte> all = SpanOf(bytes, n);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) {
    if (all[i] == static_cast<Byte>(c)) return const_cast<Byte *>(&all[i]);
  }
  return nullptr;
}

// libc++'s search of a range of 32-bit numbers, such as a caller's groups.
int32_t *absl_nullable FirstWord(const int32_t *absl_nonnull words,
                                 int32_t word, size_t n) __asm__("wmemchr");
int32_t *absl_nullable FirstWord(const int32_t *absl_nonnull words,
                                 int32_t word, size_t n) {
  std::span<const int32_t> all = SpanOf(words, n);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) {
    if (all[i] == word) return const_cast<int32_t *>(&all[i]);
  }
  return nullptr;
}

int CompareBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
                 size_t n) __asm__("memcmp");
int CompareBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
                 size_t n) {
  std::span<const Byte> left = SpanOf(one, n);
  std::span<const Byte> right = SpanOf(other, n);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) {
    if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
  }
  return 0;
}

int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) __asm__("bcmp");
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) {
  return CompareBytes(one, other, n);
}

// The two copies of stubs.cc (5), eight bytes at a time where the length
// allows: crux takes no pointer apart into bytes, and a vector of strings that
// grows moves theirs so. Any other length is one of characters.
struct [[gnu::packed, gnu::may_alias]] Word {
  uint64_t word;
};
template <typename Unit>
void CopyUnits(void *absl_nonnull d, const void *absl_nonnull s, size_t units) {
  std::span<Unit> to = SpanOf(static_cast<Unit *absl_nonnull>(d), units);
  std::span<const Unit> from =
      SpanOf(static_cast<const Unit *absl_nonnull>(s), units);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < units; ++i) to[i] = from[i];
}
void CopyForward(void *absl_nonnull d, const void *absl_nonnull s,
                 size_t n) __asm__("proof_memcpy_n");
void CopyForward(void *absl_nonnull d, const void *absl_nonnull s, size_t n) {
  if (n % sizeof(Word) == 0) {
    CopyUnits<Word>(d, s, n / sizeof(Word));
  } else {
    CopyUnits<Byte>(d, s, n);
  }
}

// memmove's two may overlap: a node of absl's B-tree moves its values up by
// one. Then the last unit goes first. (A move of none may be from null, which
// crux does not compare.)
template <typename Unit>
void MoveUnits(void *absl_nonnull d, const void *absl_nonnull s, size_t units) {
  if (units == 0) return;
  if (std::less_equal<const void *>()(d, s)) {
    CopyUnits<Unit>(d, s, units);
    return;
  }
  std::span<Unit> to = SpanOf(static_cast<Unit *absl_nonnull>(d), units);
  std::span<const Unit> from =
      SpanOf(static_cast<const Unit *absl_nonnull>(s), units);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t left = units; left > 0; --left) to[left - 1] = from[left - 1];
}
void Move(void *absl_nonnull d, const void *absl_nonnull s,
          size_t n) __asm__("proof_memmove_n");
void Move(void *absl_nonnull d, const void *absl_nonnull s, size_t n) {
  if (n % sizeof(Word) == 0) {
    MoveUnits<Word>(d, s, n / sizeof(Word));
  } else {
    MoveUnits<Byte>(d, s, n);
  }
}

// std::sort of strings, by `<` as the original is called: that it sorts is not
// proved here. (It looks at an address before the first of two strings, which
// crux refuses though nothing reads there.) The name holds libc++'s version.
void SortStrings(std::string *absl_nullable first, std::string *absl_nullable last, void *absl_nonnull less, ptrdiff_t depth, bool leftmost) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyERNS_6__lessIvvEE"
    "PNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEELb0EEEvT1_SC_"
    "T0_NS_15iterator_traitsISC_E15difference_typeEb");
void SortStrings(std::string *absl_nullable first,
                 std::string *absl_nullable last, void *absl_nonnull, ptrdiff_t,
                 bool) {
  std::span<std::string> all = SpanOf(first, static_cast<size_t>(last - first));
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t sorted = 1; sorted < all.size(); ++sorted) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i + sorted < all.size(); ++i) {
      if (all[i + 1] < all[i]) std::swap(all[i], all[i + 1]);
    }
  }
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
