// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// std::align (libc++) for the proof of a write past the page cache
// (harness_write_file.cc): the machine's address is nothing that crux knows, so
// the first aligned byte is any that is less than the alignment away.
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name, as the
// symbol it overrides (`__asm__`).
void *absl_nullable Align(
    size_t alignment, size_t size, void *absl_nonnull &start,
    size_t
        &space) __asm__("_ZNSt3__114__align_inline5alignB9nqn230108EmmRPvRm");
void *absl_nullable Align(size_t alignment, size_t size,
                          void *absl_nonnull &start, size_t &space) {
  // Read, not pinned: the most a block device asks for is a page
  // (dcfs/backing.cc:kDirectIoAlignment).
  constexpr size_t kPage = 4096;
  Check(alignment == kPage, "another-alignment");
  Check(size == g_io.data.size() && space >= size + (alignment - 1),
        "no-room-to-align");
  uint32_t skipped = Any32UpTo("skipped", static_cast<uint32_t>(kPage - 1));
  Assume(space >= size + skipped);  // As is checked above.
  std::span<char> aligned =
      SpanOf(static_cast<char *>(start), space).subspan(skipped);
  start = aligned.data();
  space -= skipped;
  g_io.aligned = aligned.first(size);
  return start;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
