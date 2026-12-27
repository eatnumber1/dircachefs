// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A literal in a line of the log, and the line's end, for the text proofs of
// functions that go on after a line: nothing is written. These are what
// log_stubs.cc, for which this is linked too, leaves to io_stubs.cc.
#include <string_view>

#include "absl/base/nullability.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
void LogLineLiteral(void *absl_nonnull, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessage19CopyToEncodedBufferILNS2_"
    "10StringTypeE0EEEvNSt3__117basic_string_viewIcNS5_11char_traitsIcEEEE");
void LogLineLiteral(void *absl_nonnull, std::string_view) {}
void LogLineFlush(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessage5FlushEv");
void LogLineFlush(void *absl_nonnull) {}
void LogLineEnd(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageD1Ev");
void LogLineEnd(void *absl_nonnull) {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
