// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/canned_diagnostics.h"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"

namespace dcfs {

std::string Diagnostic(const Place &place, std::string_view check,
                       std::string_view message, std::string_view text) {
  std::string blanks(static_cast<size_t>(place.column) - 1, ' ');
  return absl::StrFormat(
      "%s:%d:%d: error: %s [custom-%s,-warnings-as-errors]\n"
      "%5d | %s\n      | %s^~~~\n",
      place.file, place.line, place.column, message, check, place.line, text,
      blanks);
}

std::string Definition(std::string_view file, int line,
                       std::string_view header) {
  int brace = static_cast<int>(header.find('{')) + 1;
  return absl::StrCat(
      Diagnostic({.file = file, .line = line, .column = 1}, "function",
                 "function_with_body", header),
      Diagnostic({.file = file, .line = line, .column = brace}, "function",
                 "function_body", header));
}

std::string SourceFrom(int first,
                       std::initializer_list<std::string_view> lines) {
  return absl::StrCat(std::string(static_cast<size_t>(first) - 1, '\n'),
                      absl::StrJoin(lines, "\n"), "\n");
}

}  // namespace dcfs
