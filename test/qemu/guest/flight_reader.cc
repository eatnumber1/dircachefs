// SPDX-License-Identifier: MIT
#include "test/qemu/guest/flight_reader.h"

#include "absl/status/status.h"

namespace dcfs::testonly {

absl::Status DrainFlightPages(const Tracefs &, int, FlightDrainStats *) {
  return absl::UnimplementedError(
      "S1.2b: the draining reader is the next commit");
}

}  // namespace dcfs::testonly
