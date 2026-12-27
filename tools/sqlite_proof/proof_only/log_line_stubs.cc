// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What @bedrock//bedrock/proof:log_stubs lacks of LOG for the code that a proof
// over SQLite runs: a text that the compiler knows, and the end of a line.
// Nothing is written.
#include <string_view>

#include "absl/base/nullability.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
void LogLiteral(void *absl_nonnull, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessage19CopyToEncodedBufferILN"
    "S2_10StringTypeE0EEEvNSt3__117basic_string_viewIcNS5_11char_traitsIcEEE"
    "E");
void LogLiteral(void *absl_nonnull, std::string_view) {}
// The calls of it are given this name (snapshot_proof.bzl).
void LogFlush(void *absl_nonnull) __asm__("proof_log_flush");
void LogFlush(void *absl_nonnull) {}
void LogEnd(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageD1Ev");
void LogEnd(void *absl_nonnull) {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
