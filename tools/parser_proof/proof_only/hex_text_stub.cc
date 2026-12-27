// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::BytesToHexString, for the text of an error, which no proof reads: crux
// cannot follow how the real one writes its digits.
#include <string>
#include <string_view>

namespace dcfs {

// The linker resolves this name, as the symbol it overrides (the `__asm__`),
// and it returns the type that the symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)
std::string HexText(std::string_view) __asm__(
    "_ZN4absl12lts_2026081716BytesToHexStringENSt3__117basic_string_viewIcNS1_"
    "11char_traitsIcEEEE");
std::string HexText(std::string_view) { return {}; }
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace dcfs
