// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_CI_NOISY_H_
#define DCFS_TOOLS_CI_NOISY_H_

#include <span>
#include <string>
#include <string_view>

#include "tools/ci_test_driver.h"

namespace dcfs {

// One `bazel test` of CI's noisy job, called `name`: the test driver on `args`
// (its own arguments or Bazel's) in `workspace`, the absolute path of the
// checkout, with the noisy knob (test/qemu/README.md, "A noisy run"). The
// report (tools/noisy_report.h) goes to the job summary, or to standard output
// if there is none, and the logs of what failed or was flaky to
// noisy-report/logs/`name`. The status is 0 when tests failed, which is a
// finding; 1 when --runs_per_test showed that a test's runs differ
// (tools/noisy_verdicts.h); 2 when the report could not be made; and
// otherwise the driver's, as when a build fails.
int DriveCiNoisy(std::string_view name, std::span<const std::string> args,
                 std::string_view workspace, CiEnvironment environment,
                 CiHost &host);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_NOISY_H_
