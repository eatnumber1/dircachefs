// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The estimate of spin-ups, for the proof of what it is told
// (harness_spinup_monitor.cc): it keeps that, and reports when it was asked.
// And how absl moves the function that reads the counters, which holds nothing
// here: absl's own copies it onto itself at the end, which crux takes for a
// memcpy of memory that overlaps.
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/time/time.h"
#include "dcfs/spinup_estimate.h"
#include "tools/parser_proof/spinup_ghost.h"

namespace dcfs {

MonitorGhost g_monitor = {};

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
void SpinupEstimate::DisksUsed(absl::Time quiet_until, absl::Time at) {
  ++g_monitor.told.uses;
  g_monitor.told.use_from = quiet_until;
  g_monitor.told.use_at = at;
}

void SpinupEstimate::AnsweredFromCache(absl::Time at) {
  ++g_monitor.told.answers;
  g_monitor.told.answered_at = at;
}

SpinupEstimate::Rows SpinupEstimate::Report(absl::Time now) const {
  Rows rows = {};
  rows[0].spindown = now - absl::UnixEpoch();
  return rows;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// The linker resolves this name, as the symbol it overrides.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void MoveNothing(uint8_t, void *absl_nonnull, void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081722internal_any_invocable19LocalManagerTrivialENS1_"
    "14FunctionToCallEPNS1_15TypeErasedStateES4_");
void MoveNothing(uint8_t, void *absl_nonnull, void *absl_nonnull) {}

}  // namespace dcfs
