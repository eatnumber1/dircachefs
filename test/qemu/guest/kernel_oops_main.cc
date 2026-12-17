// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints KernelOopsReport (guest/kernel_oops.h) of the kernel's ring buffer,
// for guest/init's mem_report and the guests that are cut early. Exit
// status 0 whether or not the log has a failure (the host's verdict reads
// the KERNEL-OOPS: lines); 1 when the ring buffer cannot be read.
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "test/qemu/guest/kernel_log.h"
#include "test/qemu/guest/kernel_oops.h"

int main() {
  absl::StatusOr<std::string> log = dcfs::KernelLog();
  if (!log.ok()) {
    absl::FPrintF(stderr, "kernel_oops: %s\n", log.status().ToString());
    return 1;
  }
  for (const std::string &line : dcfs::KernelOopsReport(*log)) {
    absl::FPrintF(stdout, "%s\n", line);
  }
  return 0;
}
