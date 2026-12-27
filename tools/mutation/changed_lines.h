// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lines that a range of commits changes.
#ifndef DCFS_TOOLS_MUTATION_CHANGED_LINES_H_
#define DCFS_TOOLS_MUTATION_CHANGED_LINES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/mutation/mutant.h"
#include "weakens/command_runner.h"

namespace dcfs {

// The lines of the new file that each hunk of a `git diff -U0` touches. A hunk
// that only deletes touches the line before and the line after it.
std::vector<LineRange> ParseHunks(std::string_view diff);

// `range`, A..B, or the parent of B to B if the repository has no A: a new
// branch has the base 0000..., and a clone does not fetch the old tip of a
// branch that was pushed by force. `note` then says so, because the run is
// narrower than the push.
struct KnownRange {
  std::string range;
  std::string note;
};
absl::StatusOr<KnownRange> KnownRangeOf(CommandRunner &git,
                                        std::string_view workspace,
                                        std::string_view range);

// The lines of the file that the range touches.
absl::StatusOr<std::vector<LineRange>> ChangedLines(CommandRunner &git,
                                                    std::string_view workspace,
                                                    std::string_view range,
                                                    std::string_view file);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CHANGED_LINES_H_
