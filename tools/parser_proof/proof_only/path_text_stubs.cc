// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The paths that absl::StrCat joins of three pieces, and of five or more, for
// the proofs whose system calls read them. Beside report_text_stubs.cc, which
// has two and four; as there, these do as the real functions do.
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).

// absl::StrCat of three pieces.
std::string JoinThree(
    const absl::AlphaNum &, const absl::AlphaNum &,
    const absl::AlphaNum
        &) __asm__("_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_S3_");
std::string JoinThree(const absl::AlphaNum &a, const absl::AlphaNum &b,
                      const absl::AlphaNum &c) {
  std::string joined(a.Piece());
  joined += b.Piece();
  joined += c.Piece();
  return joined;
}

// ... and of more than four.
std::string JoinMore(std::initializer_list<std::string_view>) __asm__(
    "_ZN4absl12lts_2026081716strings_internal9CatPiecesESt16initializer_listIN"
    "St3__117basic_string_viewIcNS3_11char_traitsIcEEEEE");
std::string JoinMore(std::initializer_list<std::string_view> pieces) {
  std::string joined;
  for (std::string_view piece : pieces) joined += piece;
  return joined;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
