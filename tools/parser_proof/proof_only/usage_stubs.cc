// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The payload of a status, which MarkUsageError sets (dcfs/mount_dcfs.cc): a
// note of it, and the status as it was.
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/usage_ghost.h"

namespace dcfs {

constinit UsageGhost g_usage;

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// A status that gets a payload stays the code that it is, not a pointer to one
// with a text, which crux cannot compare with a code (absl/status/status.h,
// Status::SetPayload).
void *absl_nonnull StillInlined(uintptr_t status) __asm__(
    "_ZN4absl12lts_202608176Status15PrepareToModifyEm");
void *absl_nonnull StillInlined(uintptr_t status) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr): nothing looks behind it
  return reinterpret_cast<void *>(status);
}

void NotePayload(void *absl_nonnull, std::string_view, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081715status_internal9StatusRep10SetPayloadENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEENS0_4CordE");
void NotePayload(void *absl_nonnull, std::string_view url,
                 const void *absl_nonnull) {
  if (SameText(url, kUsageTypeUrl)) ++g_usage.marked;
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
