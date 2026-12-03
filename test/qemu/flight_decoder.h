// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Decoder of the binary pages that per_cpu/cpuN/trace_pipe_raw returns, in the
// ring buffer's format at the pinned kernel v6.18.59 (the note
// docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1 test 3; the layout is
// cited in flight_decoder.cc). x86_64 and little-endian only.
#ifndef TEST_QEMU_FLIGHT_DECODER_H_
#define TEST_QEMU_FLIGHT_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// One data event: its timestamp (the trace clock's value when the event was
// written: the counter, with the "counter" trace_clock) and its payload, which
// starts with the 8-byte struct trace_entry (a u16 type, a u8 of flags, a u8 of
// preempt count, an int pid) and ends with the alignment slack the writer left.
struct FlightEvent {
  uint64_t timestamp = 0;
  std::string payload;
};

struct FlightPage {
  uint64_t time_stamp = 0;     // the page's own time stamp
  bool missed_events = false;  // RB_MISSED_EVENTS: the ring lost events
  // The count of lost events, when the kernel stored it after the data
  // (RB_MISSED_STORED); 0 when it is not stored.
  uint64_t missed_count = 0;
  std::vector<FlightEvent> events;
};

// Appends the low `width` bytes of `value`, least significant first: the byte
// order of the pages and frames (x86_64 only), written in one place.
void AppendLittleEndian(std::string &out, uint64_t value, size_t width);

// Decodes one page as `trace_pipe_raw` returned it. An error is a page the
// format does not allow: shorter than its header, a commit count past its end,
// a record that runs past the committed bytes.
absl::StatusOr<FlightPage> DecodeFlightPage(std::string_view page);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_DECODER_H_
