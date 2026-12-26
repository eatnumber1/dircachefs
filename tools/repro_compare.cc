// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repro_compare.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

constexpr size_t kMinStringLength = 6;
constexpr size_t kMaxReported = 20;  // strings named for each file

// The runs of printable ASCII characters in `bytes` that are long enough.
absl::btree_set<std::string_view> PrintableStrings(std::string_view bytes) {
  absl::btree_set<std::string_view> strings;
  while (!bytes.empty()) {
    size_t length = 0;
    while (length < bytes.size() &&
           absl::ascii_isprint(static_cast<unsigned char>(bytes[length]))) {
      ++length;
    }
    if (length >= kMinStringLength) strings.insert(bytes.substr(0, length));
    // The run and the character that ended it, if one did.
    bytes.remove_prefix(std::min(length + 1, bytes.size()));
  }
  return strings;
}

size_t DifferingBytes(std::string_view a, std::string_view b) {
  size_t common = std::min(a.size(), b.size());
  size_t differing = std::max(a.size(), b.size()) - common;
  for (size_t i = 0; i < common; ++i) {
    if (a[i] != b[i]) ++differing;
  }
  return differing;
}

// The report's lines on the strings of `strings` that `others` lacks.
std::string OnlyIn(std::string_view which,
                   const absl::btree_set<std::string_view> &strings,
                   const absl::btree_set<std::string_view> &others) {
  std::string lines;
  size_t only = 0;
  for (std::string_view string : strings) {
    if (others.contains(string)) continue;
    if (++only <= kMaxReported) {
      absl::StrAppend(&lines, "  only in the ", which, ": ", string, "\n");
    }
  }
  if (only > kMaxReported) {
    absl::StrAppend(&lines, "  only in the ", which, ": ... and ",
                    only - kMaxReported, " more strings\n");
  }
  return lines;
}

}  // namespace

std::optional<std::string> BuildDifference(const BuiltFile &first,
                                           const BuiltFile &second) {
  if (first.bytes == second.bytes) return std::nullopt;
  absl::btree_set<std::string_view> in_first = PrintableStrings(first.bytes);
  absl::btree_set<std::string_view> in_second = PrintableStrings(second.bytes);
  return absl::StrCat("NOT REPRODUCIBLE: ", first.path, " (",
                      first.bytes.size(), " bytes) and ", second.path, " (",
                      second.bytes.size(), " bytes) differ in ",
                      DifferingBytes(first.bytes, second.bytes), " bytes\n",
                      OnlyIn("first", in_first, in_second),
                      OnlyIn("second", in_second, in_first));
}

}  // namespace dcfs
