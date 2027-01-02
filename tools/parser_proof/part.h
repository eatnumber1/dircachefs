// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which cases a run of a harness proves, where call_proof (proofs.bzl) makes
// several runs of its list of cases: `parts`.
#ifndef TOOLS_PARSER_PROOF_PART_H_
#define TOOLS_PARSER_PROOF_PART_H_

namespace dcfs {

// For each case of the list in turn: whether it is one of this run's, which are
// every kParts-th, from the kPart-th on. So each is in exactly one of the runs
// 0 to kParts - 1. Each case must begin from a state of its own: a check of
// what one case leaves to the next would be cut. (call_proof defines PART and
// PARTS, for these.)
template <int kPart, int kParts>
bool IsOfPart() {
  static_assert(0 <= kPart && kPart < kParts);
  static int next = 0;
  return next++ % kParts == kPart;
}

// The same of PART and PARTS, for a harness that a proof without `parts` has
// too: its one run has each case.
inline bool IsOfThisRun() {
#ifdef PART
  return IsOfPart<PART, PARTS>();
#else
  return true;
#endif
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PART_H_
