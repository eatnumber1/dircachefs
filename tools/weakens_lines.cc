// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_lines.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// The lines of the last paragraph of `message`: the one with its last
// non-blank line, by blank lines.
std::vector<std::string_view> FinalParagraph(std::string_view message) {
  message = absl::StripTrailingAsciiWhitespace(message);
  std::vector<std::string_view> lines = absl::StrSplit(message, '\n');
  size_t last = lines.size();
  while (last > 0 && absl::StripAsciiWhitespace(lines[last - 1]).empty()) {
    --last;
  }
  size_t first = last;
  while (first > 0 && !absl::StripAsciiWhitespace(lines[first - 1]).empty()) {
    --first;
  }
  std::span<const std::string_view> paragraph =
      std::span(lines).subspan(first, last - first);
  return {paragraph.begin(), paragraph.end()};
}

// A `Weakens:` line and what is wrapped under it, as it is read.
struct Open {
  WeakensLine line;
  std::vector<std::string> pieces = {};

  // Takes a line of what the author wrote, unless it is blank.
  void Add(std::string_view text) {
    text = absl::StripAsciiWhitespace(text);
    if (text.empty()) return;
    if (pieces.empty()) line.first = std::string(text);
    pieces.emplace_back(text);
  }

  WeakensLine Done() {
    line.text = absl::StrJoin(pieces, " ");
    return std::move(line);
  }
};

}  // namespace

std::vector<WeakensLine> WeakensLinesOf(std::string_view message) {
  std::vector<WeakensLine> found;
  std::optional<Open> open;
  for (std::string_view line : FinalParagraph(message)) {
    bool wrapped = absl::StartsWith(line, " ") || absl::StartsWith(line, "\t");
    if (open.has_value() && wrapped) {
      open->Add(line);
      continue;
    }
    if (open.has_value()) found.push_back(open->Done());
    open.reset();
    if (absl::ConsumePrefix(&line, "Weakens:")) {
      open.emplace().Add(line);
    }
  }
  if (open.has_value()) found.push_back(open->Done());
  return found;
}

}  // namespace dcfs
