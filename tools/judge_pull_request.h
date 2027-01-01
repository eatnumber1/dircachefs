// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_JUDGE_PULL_REQUEST_H_
#define DCFS_TOOLS_JUDGE_PULL_REQUEST_H_

#include <string>

#include "tools/ci_test_driver.h"

namespace dcfs {

// What CI's history job judges, as its step's environment says it: a pull
// request from a fork.
struct PullRequestRange {
  std::string base;
  std::string tip;
  // An existing directory for the script that starts the gate.
  std::string temporary;
};

// Runs the history gate (tools/history_gate_main.cc) in the checkout over
// `range`. The gate is the one of its start: a tip may not choose what judges
// it, so a range that starts at its tip is refused. The exit status is 0 if
// the gate passed it.
int JudgePullRequest(const PullRequestRange &range, CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_JUDGE_PULL_REQUEST_H_
