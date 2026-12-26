// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The canaries of crux's rules of memory (heap_canaries, proofs.bzl): a read or
// a write of the byte after an allocation from `new`, which crux must find, and
// both of the last byte in it, which it must allow. ANY_LENGTH allocates any
// number of bytes up to sixteen, else eight; READ_OUTSIDE and WRITE_OUTSIDE go
// after them.
//
// No check depends on what is read or written: that crux finds the access
// itself is what every proof leans on when it says that dcfs touches nothing
// outside a buffer. Its setting lax-loads-and-stores ends that for a read, and
// turns the read's test red.

#include <cstddef>
#include <iterator>

#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

size_t ALength() {
#ifdef ANY_LENGTH
  constexpr size_t kMost = 16;
  size_t length = Any32("length");
  Assume(length >= 1 && length <= kMost);
  return length;
#else
  constexpr size_t kLength = 8;
  return kLength;
#endif
}

void Prove() {
  size_t length = ALength();
  // (Volatile, so that the compiler leaves the allocation, the write and the
  // read as they are.)
  volatile std::byte *bytes = new std::byte[length];
  auto last = static_cast<ptrdiff_t>(length) - 1;
  *std::next(bytes, last) = std::byte{1};
#ifdef WRITE_OUTSIDE
  *std::next(bytes, last + 1) = std::byte{1};
#endif
#ifdef READ_OUTSIDE
  [[maybe_unused]] std::byte read = *std::next(bytes, last + 1);
#else
  [[maybe_unused]] std::byte read = *std::next(bytes, last);
#endif
  Check(length != 0, "length");
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
