// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What usage_stubs.cc notes of the payload that marks a usage error, for the
// proofs of what the mount helper is asked for.
#ifndef TOOLS_PARSER_PROOF_USAGE_GHOST_H_
#define TOOLS_PARSER_PROOF_USAGE_GHOST_H_

namespace dcfs {

struct UsageGhost {
  // How many statuses were marked as a usage error (MarkUsageError).
  int marked = 0;
};
extern UsageGhost g_usage;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_USAGE_GHOST_H_
