// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of an out-of-band change (harness_reconcile_attrs.cc) needs
// beside cache_stubs.cc: what else of the row a change makes unknown, and the
// text of the warning, which is no part of the proof: each of its strings is
// empty.
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

absl::Status ForgetNegativeDentries(Context &, InodeId dir) {
  Check(dir == g_cache.id, "negatives-inode");
  Check(g_cache.transactions > 0, "negatives-outside");
  if (Either("negatives")) return AnyErrno();
  g_cache.row.negatives_kept = false;
  return absl::OkStatus();
}

absl::Status MarkXattrsUnknown(Context &, InodeId id) {
  Check(id == g_cache.id, "xattrs-inode");
  Check(g_cache.transactions > 0, "xattrs-outside");
  if (Either("xattrs")) return AnyErrno();
  g_cache.row.xattrs_kept = false;
  return absl::OkStatus();
}

// The linker resolves the names that are given by `__asm__`, and each function
// returns the type that its symbol does.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)

// The rest of a line (log_stubs.cc).
void *absl_nonnull
LogChars(void *absl_nonnull message, const char *absl_nonnull const &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIPKcEERS2_RKT_");
void *absl_nonnull LogChars(void *absl_nonnull message,
                            const char *absl_nonnull const &) {
  return message;
}
std::string TimeText(absl::Time) __asm__(
    "_ZN4dcfs12FormatTimeOfEN4absl12lts_202608174TimeE");
std::string TimeText(absl::Time) { return {}; }
std::string StatusText(uintptr_t, int) __asm__(
    "_ZN4absl12lts_202608176Status12ToStringSlowEmNS0_18StatusToStringModeE");
std::string StatusText(uintptr_t, int) { return {}; }
// The format and its arguments, each a pointer and a length, are not looked at.
std::string
Formatted(const void *absl_nullable, uintptr_t, const void *absl_nullable, uintptr_t) __asm__(
    "_ZN4absl12lts_2026081719str_format_internal10FormatPackENS1_21Untyped"
    "FormatSpecImplENS0_4SpanIKNS1_13FormatArgImplEEE");
std::string Formatted(const void *absl_nullable, uintptr_t,
                      const void *absl_nullable, uintptr_t) {
  return {};
}
// The list of what differs, for the warning. crux cannot follow a list that
// grows while it does not know how long that is, so the first of its strings
// makes room for all: one for each field that is compared.
using Texts = std::vector<std::string>;
// A vector as it lies in memory, and what std::vector::emplace_back gives to
// its growth: where its new end goes, the element, and itself.
struct RawTexts {
  std::string *absl_nullable begin;
  std::string *absl_nullable end;
  std::string *absl_nullable room_end;
};
struct Growth {
  std::string *absl_nullable *absl_nonnull new_end;
  std::string *absl_nonnull text;
  RawTexts *absl_nonnull texts;
};
void Grow(const Growth &growth) __asm__(
    "_ZZNSt3__16vectorINS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEE"
    "EENS4_IS6_EEE12emplace_backB9nqn230108IJS6_EEERS6_DpOT_ENKUlvE0_clB9nqn"
    "230108Ev");
void Grow(const Growth &growth) {
  constexpr size_t kFields = 8;
  RawTexts &texts = *growth.texts;
  Check(texts.begin == nullptr, "more-differences-than-fields");
  std::string *absl_nonnull room =
      std::allocator<std::string>().allocate(kFields);
  texts.begin = std::construct_at(room);
  texts.end = std::next(room);
  texts.room_end = std::next(room, kFields);
  *growth.new_end = texts.end;
}
std::string Joined(const Texts &, std::string_view) __asm__(
    "_ZN4absl12lts_202608177StrJoinINSt3__16vectorINS2_12basic_stringIcNS2_11"
    "char_traitsIcEENS2_9allocatorIcEEEENS7_IS9_EEEEEES9_RKT_NS2_17basic_"
    "string_viewIcS6_EE");
std::string Joined(const Texts &, std::string_view) { return {}; }
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace dcfs
