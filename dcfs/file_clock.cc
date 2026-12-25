// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/file_clock.h"

#include "absl/time/time.h"
#include "dcfs/syscalls.h"

namespace dcfs {

absl::Time FileClockNow() {
  return absl::TimeFromTimespec(syscalls::coarse_realtime());
}

absl::Time FineClockNow() {
  return absl::TimeFromTimespec(syscalls::fine_realtime());
}

}  // namespace dcfs
