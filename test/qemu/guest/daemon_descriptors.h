// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DAEMON_DESCRIPTORS_H_
#define TEST_QEMU_GUEST_DAEMON_DESCRIPTORS_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "test/qemu/guest/daemon_costs.h"

namespace dcfs {

// What the daemon's open descriptors are (the targets of /proc/PID/fd), but for
// its counters file, which the checking daemon has open now and then.
absl::StatusOr<std::vector<std::string>> OpenDescriptors(
    const DaemonCounters &daemon);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_DESCRIPTORS_H_
