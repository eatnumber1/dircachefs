// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one place that turns a pointer and a count into a std::span, and the
// copies in and out of a byte span that keep a struct from being read through
// a cast of span.data() (-Wunsafe-buffer-usage, docs/rules/style/
// span-of-factory.md).
#ifndef BEDROCK_SPAN_OF_H_
#define BEDROCK_SPAN_OF_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

#include "absl/base/nullability.h"

namespace bedrock {

// A span over `size` elements at `data`. For a pointer and a count that
// somebody else hands us (main's argv, a buffer the kernel or libc filled,
// SQLite): the pointer and the count cannot be checked against each other
// here. A buffer of ours has a container, which makes its own span; this is
// not for it. The body is the only code of the tree inside the
// unsafe_buffer_usage pragma pair (//tools:repo_shape_test).
template <typename T>
std::span<T> SpanOf(T *absl_nullable data, size_t size) {
#pragma clang unsafe_buffer_usage begin
  return std::span<T>(data, size);
#pragma clang unsafe_buffer_usage end
}

// The bytes of `text` as uint8_t, which is what an extended attribute's value
// is set from and a BLOB column is bound from: a STRICT table refuses a TEXT
// value for it, so it takes Statement::Bind's span overload, not the
// string_view one.
inline std::span<const uint8_t> BlobOf(std::string_view text) {
  return SpanOf(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

// What a T read from the first sizeof(T) bytes of `bytes` is. The bytes may
// sit anywhere (a record in a buffer is not aligned for T); T is a plain
// value. `bytes` holds at least sizeof(T) bytes.
template <typename T>
  requires(std::is_trivially_copyable_v<T> &&
           std::is_trivially_default_constructible_v<T>)
T Load(std::span<const char> bytes) {
  std::array<char, sizeof(T)> raw{};
  std::ranges::copy(bytes.first(sizeof(T)), raw.begin());
  return std::bit_cast<T>(raw);
}

// Writes `value` into the first sizeof(T) bytes of `bytes`, which holds at
// least that many.
template <typename T>
  requires std::is_trivially_copyable_v<T>
void Store(std::span<char> bytes, const T &value) {
  std::ranges::copy(std::bit_cast<std::array<char, sizeof(T)>>(value),
                    bytes.begin());
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_SPAN_OF_H_
