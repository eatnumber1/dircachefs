// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/aligned_buffer.h"

#include <cstddef>
#include <cstdlib>
#include <span>

#include "bedrock/span_of.h"

namespace dcfs {

AlignedBuffer MakeAlignedBuffer(size_t size) {
  // chosen: the letters a to z, so that the pattern repeats every 26 bytes.
  constexpr size_t kLetters = 26;
  // aligned_alloc takes a size that is a multiple of its alignment: the
  // allocation is rounded up to whole pages, the buffer's `size` bytes are
  // the first of them.
  size_t allocation = (size + kPage - 1) / kPage * kPage;
  AlignedBuffer buf(static_cast<char *>(std::aligned_alloc(kPage, allocation)),
                    &std::free);
  std::span<char> bytes = SpanOf(buf.get(), size);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<char>('a' + (i % kLetters));
  }
  return buf;
}

}  // namespace dcfs
