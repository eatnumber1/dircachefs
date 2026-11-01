// SPDX-License-Identifier: MIT
#include "test/qemu/flight_decoder.h"

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::testonly {

absl::StatusOr<FlightPage> DecodeFlightPage(std::string_view /*page*/) {
  return absl::UnimplementedError("DecodeFlightPage");
}

}  // namespace dcfs::testonly
