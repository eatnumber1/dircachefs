// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_BEDROCK_PROOF_VERDICT_H_
#define DCFS_BEDROCK_PROOF_VERDICT_H_

#include <string>
#include <string_view>

namespace bedrock {

// Judges the output of one crux-llvm run (crux.bzl: the tool's text, then
// `exit N`). Modes:
//   valid: a proof. The tool said "Valid", exit 0, at least one path and goal,
//     every goal proved, none disproved, incomplete or unknown, no internal
//     error. A give-up, a crash or the outer limit (exit 137) is red; the
//     tool's own clocks are off (crux.bzl), so no verdict depends on one.
//   merged: `valid` of a run that joins its paths (crux.bzl, always-merge):
//     crux counts none, and a count is red. That some input reaches the checks
//     is for canaries to show (proofs.bzl, call_proof).
//   found: a canary (proofs.bzl). The tool disproved the check `what` names:
//     the tag of a `check` of a harness, or `memory` for its error on a read
//     outside an allocation, `memory-store` for that on a write, or `no-body`
//     for its error on a call of a function that nothing defines, or `matcher`
//     for that in gtest's text of a failed EXPECT_THAT; and met no other
//     internal error.
//   empty: a proof of nothing (a false assumption). Green if `valid` is red.

// What Judge says of a run.
struct Verdict {
  bool green = false;
  std::string report;  // what was counted, and the output when not green
};

Verdict Judge(std::string_view mode, std::string_view text,
              std::string_view what);

// The lines of `text` that Judge reads for `what`, and no other: the counts,
// the overall status, the exit line, an internal error, a failed assertion
// and the line of the check or the memory error `what` names. A canary whose
// run prints its whole memory for each find (36 MB for a read past the end)
// keeps only these, and Judge of the kept lines says what Judge of the whole
// text says (verdict_unit_test).
std::string KeepScanned(std::string_view text, std::string_view what);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // DCFS_BEDROCK_PROOF_VERDICT_H_
