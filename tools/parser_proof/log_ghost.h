// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a proof sees of the log (log_ghost_stubs.cc): which of the lines that
// its harness names were written, how often, at which level and about what. No
// text is kept.
#ifndef TOOLS_PARSER_PROOF_LOG_GHOST_H_
#define TOOLS_PARSER_PROOF_LOG_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace dcfs {

enum class LogLevel : uint8_t { kInfo, kWarning, kError };

// A line that the harness asks about: its level, how its first literal begins,
// and, if other lines begin so too, how one of the texts after that begins, a
// literal or a std::string_view, or how a std::string_view does that comes
// before the first literal. If nothing is said to begin it, the line has no
// literal.
struct NamedLine {
  LogLevel level;
  std::string_view begins;
  std::string_view says = {};
  std::string_view after = {};
};

// What was written of one of them.
struct WrittenLine {
  int times = 0;
  // The first number in it, which is its inode in most, the last one, and the
  // last status, as it lies in memory (raw_answer.h, Inlined).
  int64_t number = 0;
  int64_t last_number = 0;
  uintptr_t status = 0;
};

struct LogGhost {
  // The lines of the proof, which its harness gives: at most kMostLines.
  std::span<const NamedLine> named;
  // chosen: more than a request's lines.
  static constexpr size_t kMostLines = 16;
  std::array<WrittenLine, kMostLines> lines{};
  // The lines at WARNING and above that the harness does not name.
  int others = 0;
  // The line that is being written: its level, which of the named it is, if any
  // is, what came before its first literal, whether that, the text that tells
  // it from others and its first number have come, and what the line is to
  // count for then.
  static constexpr size_t kNone = kMostLines;
  LogLevel level = LogLevel::kInfo;
  size_t now = kNone;
  std::string_view before = {};
  bool begun = false;
  bool said = false;
  bool numbered = false;
  int64_t number = 0;
  int64_t last_number = 0;
  uintptr_t status = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern LogGhost g_log __asm__("proof_log_ghost");

// What was written of the line that the harness names so: the enumerators of
// its `Line` are the places in LogGhost::named.
template <typename Line>
const WrittenLine &LineOf(Line line) {
  return g_log.lines[static_cast<size_t>(line)];
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_LOG_GHOST_H_
