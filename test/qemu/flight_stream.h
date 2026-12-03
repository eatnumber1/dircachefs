// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_FLIGHT_STREAM_H_
#define TEST_QEMU_FLIGHT_STREAM_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// FLT1 frame kind (the header's u32 kind field, formerly reserved):
// 0 = a page (unmodified trace_pipe_raw read)
// 1 = a setup record (UTF-8 text, cpu = 0)
// 2 = a stats record (UTF-8 text, cpu = 0)
enum class FlightRecordKind : uint32_t {
  kPage = 0,
  kSetup = 1,
  kStats = 2,
};

// FLT1 wire format: little-endian u32 magic 0x31544c46, u16 CPU, u16
// page length, u32 kind, then the payload bytes.
// EncodeFlightFrame encodes a trace_pipe_raw page read (kind 0).
// The caller supplies 1..4096 page bytes.
std::string EncodeFlightFrame(uint16_t cpu, std::string_view page);

// Encodes a text record (kind 1 setup or kind 2 stats) with cpu 0. Text of
// 0 bytes or over 4096 is an error: the frame's length is 16 bits and the
// decoder refuses more than a page.
absl::StatusOr<std::string> EncodeFlightRecord(FlightRecordKind kind,
                                               std::string_view text);

struct FlightFrameEvent {
  uint16_t cpu;
  uint64_t timestamp;
  std::string payload;
};

struct FlightStream {
  std::vector<FlightFrameEvent> events;
  bool cut = false;
  uint64_t missed_events = 0;
  std::optional<std::string> setup;
  std::optional<std::string> stats;
};

// Whole frames survive a trailing partial write. Malformed whole headers or
// pages are errors naming the one-based frame; events sort by counter, CPU,
// then arrival order. See FlightStreamTest for the wire and truncation cases.
absl::StatusOr<FlightStream> DecodeFlightStream(std::string_view bytes);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_STREAM_H_
