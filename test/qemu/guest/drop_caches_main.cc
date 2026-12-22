// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// /bin/drop_caches: the drop of the kernel's caches that guest/lib.sh's
// drop_caches makes after its sync (guest.h, DropKernelCaches). Exits 1 and
// says why on a failure.
#include <iostream>

#include "absl/status/status.h"
#include "test/qemu/guest/guest.h"

int main() {
  absl::Status status = dcfs::DropKernelCaches();
  if (!status.ok()) {
    std::cerr << "drop_caches: " << status << "\n";
    return 1;
  }
  return 0;
}
