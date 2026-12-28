// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How an apalache_test (third_party/tlaplus/apalache.bzl) judges a run of
// Apalache by what it printed and exited with.
#ifndef DCFS_TOOLS_APALACHE_TEST_RUNNER_H_
#define DCFS_TOOLS_APALACHE_TEST_RUNNER_H_

#include <string>

#include "tools/tlc_test_runner.h"

namespace dcfs {

enum class ApalacheOutcome {
  // Every state up to the last has the invariant.
  kNoError,
  // The state after the last step can lack the invariant, and none before it.
  kViolation,
};

// Why `run`, a check of `length` steps, did not end as `expected`; empty if it
// did. The same program records a run of Apalache and one of TLC, hence the
// type.
std::string WrongApalacheOutcome(const TlcRun &run, int length,
                                 ApalacheOutcome expected);

}  // namespace dcfs

#endif  // DCFS_TOOLS_APALACHE_TEST_RUNNER_H_
