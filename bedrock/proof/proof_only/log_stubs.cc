// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LOG and VLOG for the proofs of functions that go on after a line: nothing is
// written. A line says what was done, and nothing decides by it. (`void *` is
// absl's object for the message, whose header is absl's own; what
// tools/parser_proof's io_stubs.cc has of it is not repeated.)
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"

namespace bedrock {

// The linker resolves these names, as the symbols they override (the `__asm__`
// of each), and each returns the type that its symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)
void LogStartInfo(void *absl_nonnull, const void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_7InfoTagE");
void LogStartInfo(void *absl_nonnull, const void *absl_nonnull, int) {}
void LogStartWarning(void *absl_nonnull, const void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_10WarningTagE");
void LogStartWarning(void *absl_nonnull, const void *absl_nonnull, int) {}

void LogText(void *absl_nonnull, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessage19CopyToEncodedBufferILNS2_"
    "10StringTypeE1EEEvNSt3__117basic_string_viewIcNS5_11char_traitsIcEEEE");
void LogText(void *absl_nonnull, std::string_view) {}

void *absl_nonnull
LogView(void *absl_nonnull message, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEE");
void *absl_nonnull LogView(void *absl_nonnull message, std::string_view) {
  return message;
}
void *absl_nonnull
LogString(void *absl_nonnull message, const std::string &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsERKNSt3__"
    "112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEE");
void *absl_nonnull LogString(void *absl_nonnull message, const std::string &) {
  return message;
}
void *absl_nonnull LogLong(void *absl_nonnull message, const int64_t &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIlEERS2_RKT_");
void *absl_nonnull LogLong(void *absl_nonnull message, const int64_t &) {
  return message;
}
void *absl_nonnull
LogUnsigned(void *absl_nonnull message, const uint64_t &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsImEERS2_RKT_");
void *absl_nonnull LogUnsigned(void *absl_nonnull message, const uint64_t &) {
  return message;
}
void *absl_nonnull LogVerbosity(void *absl_nonnull message, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessage13WithVerbosityEi");
void *absl_nonnull LogVerbosity(void *absl_nonnull message, int) {
  return message;
}
bool VlogIsOn(void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal8VLogSite14SlowIsEnabled1Ei");
bool VlogIsOn(void *absl_nonnull, int) { return false; }
bool VlogIsOnAt(void *absl_nonnull, int, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal8VLogSite13SlowIsEnabledEii");
bool VlogIsOnAt(void *absl_nonnull, int, int) { return false; }
// A name (bedrock/escape.h), for a line.
std::string EscapedName(std::string_view) __asm__(
    "_ZN7bedrock11EscapeBytesENSt3__117basic_string_viewIcNS0_11ch"
    "ar_traitsIcEEEE");
std::string EscapedName(std::string_view) { return {}; }
// An errno's name, for a line.
const void *absl_nonnull ErrnoText(int) __asm__("strerrorname_np");
const void *absl_nonnull ErrnoText(int) { return ""; }
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace bedrock
