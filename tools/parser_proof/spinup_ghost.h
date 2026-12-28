// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a call of SpinupMonitor told the estimate (proof_only/estimate_stubs.cc)
// and what the disks' counters say.
#ifndef TOOLS_PARSER_PROOF_SPINUP_GHOST_H_
#define TOOLS_PARSER_PROOF_SPINUP_GHOST_H_

#include "absl/time/time.h"
#include "dcfs/disk_counters.h"

namespace dcfs {

// What one call told the estimate and asked of the counters, or is to.
struct Told {
  int looks = 0;
  int uses = 0;
  int answers = 0;
  absl::Time use_from;
  absl::Time use_at;
  absl::Time answered_at;
};
struct MonitorGhost {
  Told told;
  // What the counters say: whether they can be read, and what.
  bool unreadable = false;
  DiskIos ios;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern MonitorGhost g_monitor __asm__("proof_monitor");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SPINUP_GHOST_H_
