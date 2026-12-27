// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The `Weakens:` lines of a commit message: the one reader of the weakens
// check (tools/weakens.h, WeakensWaiver) and of the history gate's run-set
// stage (tools/history_gate_main.cc), which must not disagree about what a
// commit says.
#ifndef DCFS_TOOLS_WEAKENS_LINES_H_
#define DCFS_TOOLS_WEAKENS_LINES_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// One `Weakens:` line of a message.
struct WeakensLine {
  // The first line of what the author wrote, stripped: what follows `Weakens:`,
  // or the line under it when nothing does. Empty when there is no text.
  std::string first;
  // The whole of it, the lines indented under `Weakens:` joined by single
  // spaces.
  std::string text = {};
};

// The lines of the message's last paragraph (the one with its last non-blank
// line, by blank lines) that start with `Weakens:`, the capital W and the
// colon as written, in order, each with the lines after it that start with a
// space or a tab (a wrapped line). A `Weakens:` line anywhere else is not read.
std::vector<WeakensLine> WeakensLinesOf(std::string_view message);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_LINES_H_
