// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules on commands that name processes: kill, pkill, killall and pgrep.
#ifndef DCFS_TOOLS_AGENTS_KILL_RULES_H_
#define DCFS_TOOLS_AGENTS_KILL_RULES_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "groundrules/refusal.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/process_table.h"
#include "tools/agents/shell_command.h"

namespace dcfs {

// The refusal of a command among `commands` that signals a process that is
// neither the caller's nor in its checkout, or that may. An orphan of any lane
// may be stopped. Adds to `notes` what the caller should know of one that is
// allowed.
std::optional<Refusal> CheckKill(std::span<const RunCommand> commands,
                                 const AgentCheckout &checkout,
                                 const ProcessTable &processes,
                                 std::vector<std::string> &notes);

// The refusal of `words`, a pgrep or pkill with -f, whose pattern matches
// `text`, the whole command: the shell that runs it has that text in its
// command line.
std::optional<Refusal> CheckMatchesItself(std::span<const std::string> words,
                                          std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_KILL_RULES_H_
