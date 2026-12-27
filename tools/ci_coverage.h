// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_CI_COVERAGE_H_
#define DCFS_TOOLS_CI_COVERAGE_H_

#include <span>
#include <string>

#include "tools/ci_test_driver.h"

namespace dcfs {

// CI's coverage job: `bazel coverage` of our code (.bazelrc, `coverage`) over
// the tests that `args`, Bazel's own, select. Its report, cut to our code,
// goes to ci-coverage/coverage.lcov, which the workflow uploads. A harness
// that silently stopped shipping profiles must not publish an empty report, so
// the report must have hits in files that only a host test, only a guest and
// only the end-to-end tests run. Then the gate (tools/coverage_gate.h) judges
// it, and what it says goes to ci-coverage/gate.txt, of which the coverage
// badge is made. The exit status is Bazel's, or 1 if the report does not pass.
int DriveCiCoverage(std::span<const std::string> args,
                    const CiEnvironment &environment, CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_COVERAGE_H_
