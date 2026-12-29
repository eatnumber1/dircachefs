// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_program.h"

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"

namespace dcfs {

int RunCiProgram(
    absl::FunctionRef<int(const CiVariables &, CiHost &)> program) {
  auto environment = ReadEnvironment();
  CiVariables variables(environment.begin(), environment.end());
  // A workspace it cannot enter, or signals it cannot pass on to the gate it
  // runs, ends it before the program runs.
  CiSystemHost host = CiHostFor(variables);
  absl::Status started = CiEnterWorkspace(variables);
  if (started.ok()) started = CiForwardSignals(host);
  if (!started.ok()) {
    absl::FPrintF(stderr, "test.sh: %s\n", started.ToString());
    return 1;
  }
  return program(variables, host);
}

}  // namespace dcfs
