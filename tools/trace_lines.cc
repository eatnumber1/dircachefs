// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/trace_lines.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// absl::StartsWith, as a loop that crux can run (it has no memcmp).
bool HasPrefix(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (text[i] != prefix[i]) return false;
  }
  return true;
}

bool HasAnyTagAsPrefix(std::string_view text) {
  return absl::c_any_of(kTraceTags, [text](std::string_view tag) {
    return HasPrefix(text, tag);
  });
}

}  // namespace

std::string_view FromTag(std::string_view line, std::string_view tag) {
  while (!line.empty() && !HasPrefix(line, tag)) line.remove_prefix(1);
  return line;
}

std::string_view FromAnyTag(std::string_view line) {
  while (!line.empty() && !HasAnyTagAsPrefix(line)) line.remove_prefix(1);
  return line;
}

std::string RecordedLines(std::string_view serial) {
  std::string recorded;
  for (std::string_view line : absl::StrSplit(serial, '\n')) {
    std::string clean(line);
    std::erase(clean, '\r');
    if (std::string_view part = FromAnyTag(clean); !part.empty()) {
      absl::StrAppend(&recorded, part, "\n");
    }
  }
  return recorded;
}

}  // namespace dcfs
