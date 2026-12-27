// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_CI_PROGRAM_H_
#define DCFS_TOOLS_CI_PROGRAM_H_

#include "absl/functional/function_ref.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

namespace dcfs {

// The main() of a program of CI: `program` in the checkout, given the
// environment and the real host, with SIGINT and SIGTERM passed on to what it
// runs (tools/ci_system_host.h); its exit status. A process that cannot be set
// up so says why, and the status is 1. Call it before any other thread starts.
int RunCiProgram(absl::FunctionRef<int(const CiVariables &, CiHost &)> program);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_PROGRAM_H_
