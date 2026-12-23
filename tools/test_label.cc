// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_label.h"

#include <cstddef>
#include <string_view>

#include "absl/strings/ascii.h"

namespace dcfs {
namespace {

// Whether `c` can be part of a target name or label.
bool InName(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '.' || c == '/' || c == '-' || c == '+' || c == ':';
}

}  // namespace

bool NamesLabel(std::string_view line, std::string_view label) {
  for (size_t at = line.find(label); at != std::string_view::npos;
       at = line.find(label, at + 1)) {
    bool before = at == 0 || !InName(line[at - 1]);
    size_t end = at + label.size();
    // A label has one colon, so one after it ends it only before a space or
    // the end of the line (`//a:u: why`), and a full stop only so.
    auto ends_sentence = [&](char c) {
      return line[end] == c &&
             (end + 1 == line.size() ||
              absl::ascii_isspace(static_cast<unsigned char>(line[end + 1])));
    };
    bool after = end == line.size() || !InName(line[end]) ||
                 ends_sentence(':') || ends_sentence('.');
    if (before && after) return true;
  }
  return false;
}

}  // namespace dcfs
