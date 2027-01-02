// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a call of SpinupMonitor told the estimate
// (proof_only/shared_estimate_stubs.cc), what the disks' counters say, and who
// else looks at them.
#ifndef TOOLS_PARSER_PROOF_SPINUP_GHOST_H_
#define TOOLS_PARSER_PROOF_SPINUP_GHOST_H_

#include <atomic>
#include <cstdint>

#include "absl/base/nullability.h"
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
  // The CPU that runs the next answer.
  int cpu = 0;
  // All that the estimate was told to count, and when it began.
  int64_t from_cache = 0;
  int64_t passed_on = 0;
  absl::Time start;
  // What it says when the counters were last read, and what it said before this
  // call.
  absl::Time cells_look;
  absl::Time cells_look_before;
  // The monitor's note that a look is wanted, if others may look too: whether
  // the lock of a look was tried in this call, how often it was had, whether
  // another held it, and whether another tried it in vain just before it was
  // given back.
  std::atomic<bool> *absl_nullable wanted = nullptr;
  bool tried = false;
  int taken = 0;
  bool another_looks = false;
  bool another_asked = false;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern MonitorGhost g_monitor __asm__("proof_monitor");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SPINUP_GHOST_H_
