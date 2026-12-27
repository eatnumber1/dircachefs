// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_ERROR_LINES_H_
#define TEST_QEMU_GUEST_ERROR_LINES_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_split.h"

namespace dcfs {

// Whether `line` starts with Abseil's error severity prefix `EMMDD `: the
// letter, four digits of the month and day, and a space. (A test of the
// letter alone would also take a continuation line of a message that starts
// with an E.)
inline bool HasErrorPrefix(std::string_view line) {
  constexpr size_t kDateDigits = 4;
  if (line.size() < kDateDigits + 2 || line[0] != 'E' ||
      line[kDateDigits + 1] != ' ') {
    return false;
  }
  return absl::c_all_of(line.substr(1, kDateDigits),
                        [](char c) { return c >= '0' && c <= '9'; });
}

// The lines of a daemon's log that carry the error severity prefix.
inline std::vector<std::string> ErrorLines(std::string_view log) {
  std::vector<std::string> lines;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    if (HasErrorPrefix(line)) lines.emplace_back(line);
  }
  return lines;
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ERROR_LINES_H_
