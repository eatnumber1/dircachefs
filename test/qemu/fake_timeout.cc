// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for timeout(1) for tests of scripts/run-qemu.sh
// (run_qemu_limit_test): it runs nothing and exits with the status the
// environment's FAKE_TIMEOUT_STATUS names, as a timeout whose command met its
// limit, or did not, would. coreutils' timeout exits 124 at the limit and
// busybox's 143 (row F1523): run-qemu.sh must read both as the limit.
#include <cstdlib>

int main() {
  const char *status = std::getenv("FAKE_TIMEOUT_STATUS");
  return status != nullptr ? std::atoi(status) : 1;
}
