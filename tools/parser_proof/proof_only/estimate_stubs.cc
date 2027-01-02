// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The estimate of spin-ups, for the proof of what it is told
// (harness_shared_estimate.cc): it keeps that, and reports when it was asked.
#include "absl/time/time.h"
#include "dcfs/spinup_estimate.h"
#include "tools/parser_proof/estimate_ghost.h"

namespace dcfs {

EstimateGhost g_estimate = {};

SpinupEstimate::SpinupEstimate(absl::Time start)
    : without_dcfs_(start), with_dcfs_(start) {
  g_estimate.start = start;
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
void SpinupEstimate::DisksUsed(absl::Time quiet_until, absl::Time at) {
  ++g_estimate.uses;
  g_estimate.use_from = quiet_until;
  g_estimate.use_at = at;
  g_estimate.answers_before_use = g_estimate.answers;
}

void SpinupEstimate::AnsweredFromCache(absl::Time at) {
  if (g_estimate.answers == 0) g_estimate.first_answered_at = at;
  ++g_estimate.answers;
  g_estimate.last_answered_at = at;
}

SpinupEstimate::Rows SpinupEstimate::Report(absl::Time now) const {
  ++g_estimate.reports;
  Rows rows = {};
  rows[0].spindown = now - absl::UnixEpoch();
  return rows;
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
