// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for timeout(1) for tests of scripts/run-qemu.sh
// (run_qemu_limit_test): it runs nothing and exits with the status the
// environment's FAKE_TIMEOUT_STATUS names, as a timeout whose command met its
// limit, or did not, would. coreutils' timeout exits 124 at the limit and
// busybox's 143 (row F1523): run-qemu.sh must read both as the limit.
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

int main() {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  if (!environment.ok()) return 1;
  std::optional<std::string> status = environment->Get("FAKE_TIMEOUT_STATUS");
  int code = 0;
  if (!status.has_value() || !absl::SimpleAtoi(*status, &code)) return 1;
  return code;
}
