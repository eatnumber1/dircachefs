// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_JUDGE_SUBMITS_H_
#define DCFS_TOOLS_JUDGE_SUBMITS_H_

#include <string>

#include "tools/ci_test_driver.h"

namespace dcfs {

// What CI's history job judges, as its step's environment says it.
struct PushedRange {
  // The last judged commit, or the base of a pull request.
  std::string start;
  std::string tip;
  // The commits main had after each merge since `start`, with spaces between
  // them (tools/last_judged.h). A pull request has none: it is one range.
  std::string submits = {};
  bool pull_request = false;
  // An existing directory for the script that starts the gate.
  std::string temporary;
};

// Runs the history gate (tools/history_gate_main.cc) in the checkout over each
// submit of `range`, as the merge queue did. The gate is the one of the
// submit's start: a tip may not choose what judges it, so a range that starts
// at its tip is refused. The exit status is 0 if every submit passed. A
// refused submit does not hide what is wrong with the next; a step that failed
// ends the run.
int JudgeSubmits(const PushedRange &range, CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_JUDGE_SUBMITS_H_
