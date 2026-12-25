// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/state_dump.h"

#include <cstddef>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// `line` as the kernel wrote it: no echoes and no stamp before it, no CR after.
std::string_view Message(std::string_view line) {
  while (absl::ConsumePrefix(&line, "^_")) {
  }
  absl::ConsumeSuffix(&line, "\r");
  if (!absl::StartsWith(line, "[")) return line;
  std::size_t close = line.find("] ");
  return close == std::string_view::npos ? line : line.substr(close + 2);
}

}  // namespace

std::vector<bool> StateDumpTraces(const std::vector<std::string_view> &lines) {
  std::vector<bool> traces(lines.size(), false);
  // Of the dump that has begun and not ended: its traces so far, and whether
  // the last task has had none yet.
  std::vector<std::size_t> found;
  bool in_dump = false;
  bool task = false;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    std::string_view message = Message(lines[i]);
    if (message == kStateDumpBegin) {
      in_dump = true;
      task = false;
      found.clear();
    } else if (message == kStateDumpEnd) {
      for (std::size_t trace : found) traces[trace] = true;
      in_dump = false;
      found.clear();
    } else if (in_dump && absl::StartsWith(message, "task:")) {
      task = true;
    } else if (in_dump && task && message == "Call Trace:") {
      found.push_back(i);
      task = false;
    }
  }
  return traces;
}

}  // namespace dcfs
