// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FIXED_STRING_H_
#define DCFS_FIXED_STRING_H_

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

namespace dcfs {

// Declared, never defined, and not constexpr: a consteval FixedString that
// reaches it does not compile, which is how an array that is not a NUL-
// terminated string is refused.
void FixedStringNeedsANulTerminatedArray();

// A string literal as a value, so that fragments of a constant string, such
// as the SQL of dcfs/sql_statements.h, are named constants joined at compile
// time (docs/style.md rule-macros-discouraged: no macro splices a literal):
//
//   inline constexpr auto kText = FixedString("a, ") + kFragment;
//   inline constexpr std::string_view kView = kText;
//
// The view is of the constant `kText`, which lives for the whole program.
template <std::size_t kSize>
struct FixedString {
  // NOLINTNEXTLINE(google-explicit-constructor): a literal is a FixedString.
  consteval FixedString(const char (&text)[kSize + 1]) {
    if (text[kSize] != '\0') FixedStringNeedsANulTerminatedArray();
    std::copy_n(text, kSize + 1, chars);
  }
  consteval FixedString() = default;

  // NOLINTNEXTLINE(google-explicit-constructor): a view is how callers use it.
  constexpr operator std::string_view() const { return {chars, kSize}; }
  [[nodiscard]] constexpr std::size_t size() const { return kSize; }

  char chars[kSize + 1] = {};
};

template <std::size_t kSize>
FixedString(const char (&)[kSize]) -> FixedString<kSize - 1>;

template <std::size_t kLeft, std::size_t kRight>
consteval FixedString<kLeft + kRight> operator+(
    const FixedString<kLeft> &left, const FixedString<kRight> &right) {
  FixedString<kLeft + kRight> joined;
  std::copy_n(left.chars, kLeft, joined.chars);
  std::copy_n(right.chars, kRight + 1,
              std::span(joined.chars).subspan(kLeft).begin());
  return joined;
}

}  // namespace dcfs

#endif  // DCFS_FIXED_STRING_H_
