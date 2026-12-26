// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What runs a test on its own, read from the workflow and the test graph
// (row F4028, row F3064): the history gate's formal stage for a manual TLC
// test, a CI job that selects it by a tag it carries or names its label, or
// a test_suite that a job on a schedule or a push runs and Bazel expands to
// it. Shared by tools/unrun_exact_pins_test.cc,
// tools/supported_filesystems_test.cc and tools/kernel_pins_test.cc.
#ifndef DCFS_TOOLS_CI_RUNNERS_H_
#define DCFS_TOOLS_CI_RUNNERS_H_

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "tools/guest_test_graph.h"

namespace dcfs {

// The tests Bazel expands each test_suite to, by the suite's label.
using Suites = absl::btree_map<std::string, absl::btree_set<std::string>>;

// What runs the rule on its own, or "": the formal stage for a manual TLC
// test, or a CI job of the workflow `ci`: a `--tag=` of a step's `run:` that
// the test carries (a tag that goes on in a `${{ }}` expression is a prefix),
// its label named there, or a test_suite of `suites` that a job on a schedule
// or a push runs and that holds it.
//
// With `nightly`, only a job that runs on a daily schedule (or on every
// trigger) counts, not one that only a weekly or another cron string runs.
std::string RunnerOf(const std::string &label, const GuestRule &rule,
                     std::string_view ci, const Suites &suites,
                     bool nightly = false);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_RUNNERS_H_
