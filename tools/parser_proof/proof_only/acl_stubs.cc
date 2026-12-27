// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the proofs of dcfs/nfs4_acl.cc (acl_proofs.bzl) are told beside
// bedrock/proof/proof_only/stubs.cc. Each is what the original does, but for
// the limit that 2 states.
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they define (the `__asm__` of each).

using Byte = unsigned char;

// 1. bcmp: 0 if the bytes are the same, else not.
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) __asm__("bcmp");
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) {
  std::span<const Byte> left = SpanOf(one, n);
  std::span<const Byte> right = SpanOf(other, n);
  Byte differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) differ |= left[i] ^ right[i];
  return differ;
}

// 2. A copy whose length is a value (crux.bzl), forward as in stubs.cc, but in
// blocks while there are whole ones: crux copies a block of a fixed size as it
// lies, where a byte of it that nobody wrote, such as the padding of an Entry,
// may not be loaded. The rest goes byte by byte.
// Right, as there, while the destination does not lie inside the source ahead
// of it. None here does: in the linked module PosixAclOf and the vector of its
// entries copy to new blocks only, and no function of Abseil's B-tree, which
// moves entries up for a new one, calls either of the two.
constexpr size_t kBlock = 16;
struct Block {
  std::array<Byte, kBlock> bytes;
};
void ForwardMove(Block *absl_nonnull d, const Block *absl_nonnull s,
                 size_t n) __asm__("proof_memmove_n");
void ForwardCopy(Block *absl_nonnull d, const Block *absl_nonnull s,
                 size_t n) __asm__("proof_memcpy_n");
void ForwardMove(Block *absl_nonnull d, const Block *absl_nonnull s, size_t n) {
  size_t whole = n / sizeof(Block);
  size_t rest = n % sizeof(Block);
  std::span<Block> to = SpanOf(d, whole + 1);
  std::span<const Block> from = SpanOf(s, whole + 1);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < whole; ++i) to[i] = from[i];
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < rest; ++i) {
    to[whole].bytes[i] = from[whole].bytes[i];
  }
}
void ForwardCopy(Block *absl_nonnull d, const Block *absl_nonnull s, size_t n) {
  ForwardMove(d, s, n);
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

// 3. An error Status with no text, as in bedrock/proof/proof_only/stubs.cc.
absl::Status ProducedErrnoToStatus(int, std::string_view) {
  return InternalErrorBuilder();
}

}  // namespace bedrock
