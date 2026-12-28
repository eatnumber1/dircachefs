// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LOG for the proofs of what is logged (log_ghost.h): over those of io_stubs.cc
// and bedrock's log_stubs.cc, for which this is linked too, and which keep
// nothing. (`void *` is absl's object for the message, whose header is absl's
// own.)
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "tools/parser_proof/log_ghost.h"

namespace dcfs {

LogGhost g_log;

namespace {

void Begin(LogLevel level) {
  g_log.level = level;
  g_log.now = LogGhost::kNone;
  g_log.before = {};
  g_log.begun = false;
  g_log.said = false;
  g_log.numbered = false;
  g_log.number = 0;
  g_log.last_number = 0;
  g_log.status = 0;
}

void Number(int64_t number) {
  g_log.last_number = number;
  if (g_log.numbered) return;
  g_log.numbered = true;
  g_log.number = number;
}

// (crux has no memcmp, which starts_with calls.)
bool Begins(std::string_view text, std::string_view begins) {
  if (text.size() < begins.size()) return false;
  for (size_t at = 0; at < begins.size(); ++at) {
    if (text[at] != begins[at]) return false;
  }
  return true;
}

// The first literal of a line: which of the named begins so.
void Start(std::string_view text) {
  std::span<const NamedLine> named = g_log.named;
  for (size_t at = 0; at < named.size(); ++at) {
    if (named[at].level != g_log.level || named[at].begins.empty() ||
        !Begins(text, named[at].begins) ||
        !Begins(g_log.before, named[at].after)) {
      continue;
    }
    g_log.now = at;
    g_log.said = named[at].says.empty();
    return;
  }
}

// The end of a line without a literal.
void StartOfNone() {
  std::span<const NamedLine> named = g_log.named;
  for (size_t at = 0; at < named.size(); ++at) {
    if (named[at].level != g_log.level || !named[at].begins.empty()) continue;
    g_log.now = at;
    g_log.said = true;
    return;
  }
}

// A later text: of the lines that begin as this one, the one that says so.
void GoOn(std::string_view text) {
  if (g_log.now == LogGhost::kNone || g_log.said) return;
  std::span<const NamedLine> named = g_log.named;
  std::string_view begins = named[g_log.now].begins;
  for (size_t at = g_log.now; at < named.size(); ++at) {
    if (named[at].level == g_log.level && Begins(begins, named[at].begins) &&
        Begins(text, named[at].says)) {
      g_log.now = at;
      g_log.said = true;
      return;
    }
  }
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
void BeginInfo(void *absl_nonnull, const void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_7InfoTagE");
void BeginInfo(void *absl_nonnull, const void *absl_nonnull, int) {
  Begin(LogLevel::kInfo);
}
void BeginWarning(void *absl_nonnull, const void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_10WarningTagE");
void BeginWarning(void *absl_nonnull, const void *absl_nonnull, int) {
  Begin(LogLevel::kWarning);
}
void BeginError(void *absl_nonnull, const void *absl_nonnull, int) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_8ErrorTagE");
void BeginError(void *absl_nonnull, const void *absl_nonnull, int) {
  Begin(LogLevel::kError);
}

void Literal(void *absl_nonnull, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessage19CopyToEncodedBufferILNS2_"
    "10StringTypeE0EEEvNSt3__117basic_string_viewIcNS5_11char_traitsIcEEEE");
void Literal(void *absl_nonnull, std::string_view text) {
  if (g_log.begun) {
    GoOn(text);
    return;
  }
  g_log.begun = true;
  Start(text);
}

void *absl_nonnull Said(void *absl_nonnull message, std::string_view) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEE");
void *absl_nonnull Said(void *absl_nonnull message, std::string_view text) {
  if (!g_log.begun) g_log.before = text;
  GoOn(text);
  return message;
}

void *absl_nonnull
SignedNumber(void *absl_nonnull message, const int64_t &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIlEERS2_RKT_");
void *absl_nonnull SignedNumber(void *absl_nonnull message,
                                const int64_t &number) {
  Number(number);
  return message;
}
void *absl_nonnull
UnsignedNumber(void *absl_nonnull message, const uint64_t &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsImEERS2_RKT_");
void *absl_nonnull UnsignedNumber(void *absl_nonnull message,
                                  const uint64_t &number) {
  Number(static_cast<int64_t>(number));
  return message;
}
void *absl_nonnull
SaidStatus(void *absl_nonnull message, const uintptr_t &) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessagelsINS0_"
    "6StatusEEERS2_RKT_");
void *absl_nonnull SaidStatus(void *absl_nonnull message,
                              const uintptr_t &status) {
  g_log.status = status;
  return message;
}

void Flush(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessage5FlushEv");
void Flush(void *absl_nonnull) {
  if (!g_log.begun) StartOfNone();
  if (g_log.now == LogGhost::kNone || !g_log.said) {
    if (g_log.level != LogLevel::kInfo) ++g_log.others;
    return;
  }
  WrittenLine &line = g_log.lines[g_log.now];
  ++line.times;
  line.number = g_log.number;
  line.last_number = g_log.last_number;
  line.status = g_log.status;
}
void End(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageD1Ev");
void End(void *absl_nonnull) {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
