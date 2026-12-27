// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules on commands that have a better way: sed in place and a test run by
// hand.
#ifndef DCFS_TOOLS_AGENTS_COMMAND_RULES_H_
#define DCFS_TOOLS_AGENTS_COMMAND_RULES_H_

#include <optional>
#include <span>

#include "groundrules/refusal.h"
#include "tools/agents/shell_command.h"

namespace dcfs {

// The refusal of a sed among `commands` that edits files in place.
std::optional<Refusal> CheckSedInPlace(std::span<const RunCommand> commands);

// The refusal of a command among `commands` that runs a test outside Bazel,
// known by its name: `x_test`, `x_test.py`, `x_test.sh`, pytest or unittest.
std::optional<Refusal> CheckDirectTest(std::span<const RunCommand> commands);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_COMMAND_RULES_H_
