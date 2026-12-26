// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/canned_diagnostics.h"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "gtest/gtest.h"

namespace dcfs {

std::string Diagnostic(std::string_view place, std::string_view check,
                       std::string_view message, std::string_view text) {
  std::vector<std::string_view> parts = absl::StrSplit(place, ':');
  size_t column = 0;
  EXPECT_TRUE(absl::SimpleAtoi(parts.back(), &column)) << place;
  return absl::StrFormat(
      "%s: error: %s [custom-%s,-warnings-as-errors]\n"
      "%5s | %s\n      | %s^~~~\n",
      place, message, check, parts[1], text, std::string(column - 1, ' '));
}

std::string Definition(std::string_view place, std::string_view header) {
  return absl::StrCat(Diagnostic(absl::StrCat(place, ":1"), "function",
                                 "function_with_body", header),
                      Diagnostic(absl::StrCat(place, ":", header.find('{') + 1),
                                 "function", "function_body", header));
}

std::string SourceFrom(int first,
                       std::initializer_list<std::string_view> lines) {
  return absl::StrCat(std::string(static_cast<size_t>(first) - 1, '\n'),
                      absl::StrJoin(lines, "\n"), "\n");
}

}  // namespace dcfs
