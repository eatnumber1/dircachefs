// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_FLIGHT_STREAM_H_
#define TEST_QEMU_FLIGHT_STREAM_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// FLT1 wire format: little-endian u32 magic 0x31544c46, u16 CPU, u16
// page length, u32 reserved (zero), then the unmodified trace_pipe_raw read.
// The caller supplies 1..4096 page bytes.
std::string EncodeFlightFrame(uint16_t cpu, std::string_view page);

struct FlightFrameEvent {
  uint16_t cpu;
  uint64_t timestamp;
  std::string payload;
};

struct FlightStream {
  std::vector<FlightFrameEvent> events;
  bool cut = false;
  uint64_t missed_events = 0;
};

// Whole frames survive a trailing partial write. Malformed whole headers or
// pages are errors naming the one-based frame; events sort by counter, CPU,
// then arrival order. See FlightStreamTest for the wire and truncation cases.
absl::StatusOr<FlightStream> DecodeFlightStream(std::string_view bytes);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_STREAM_H_
