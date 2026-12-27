// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rules on commands that run Bazel.
#ifndef DCFS_TOOLS_AGENTS_BAZEL_RULES_H_
#define DCFS_TOOLS_AGENTS_BAZEL_RULES_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "groundrules/refusal.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/shell_command.h"

namespace dcfs {

// Whether `words` run Bazel.
bool IsBazel(std::span<const std::string> words);

// The refusal of `words`, a Bazel command, if they are a `bazel run` with the
// configuration `fast`, which only tests have.
std::optional<Refusal> CheckRunFast(std::span<const std::string> words);

// The refusal of a Bazel command that an agent runs in `directory` if that is
// in the main checkout, which is not the agent's.
std::optional<Refusal> CheckLane(const AgentCheckout &checkout,
                                 std::string_view directory);

// The refusal of a pipe from Bazel into tail, head or grep that an `&&`
// follows, without pipefail: the `&&` then goes by the pager's exit status.
std::optional<Refusal> CheckPipedBazel(std::span<const SimpleCommand> commands);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_BAZEL_RULES_H_
