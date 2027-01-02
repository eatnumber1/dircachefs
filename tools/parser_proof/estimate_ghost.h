// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a SpinupEstimate was told (proof_only/estimate_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_ESTIMATE_GHOST_H_
#define TOOLS_PARSER_PROOF_ESTIMATE_GHOST_H_

#include "absl/time/time.h"

namespace dcfs {

struct EstimateGhost {
  absl::Time start;
  int uses = 0;
  absl::Time use_from;
  absl::Time use_at;
  // How many answers it had been told of at the use, and the times of the first
  // and the last of all.
  int answers_before_use = 0;
  int answers = 0;
  absl::Time first_answered_at;
  absl::Time last_answered_at;
  int reports = 0;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern EstimateGhost g_estimate __asm__("proof_estimate");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ESTIMATE_GHOST_H_
