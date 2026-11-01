// SPDX-License-Identifier: MIT
// Decoder of the binary pages that /sys/kernel/tracing/per_cpu/cpuN/
// trace_pipe_raw returns (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1
// test 3). The format is the ring buffer's, at the pinned kernel v6.18.59:
// a page is a struct buffer_data_page (a u64 time stamp, a 64-bit commit word
// whose low 30 bits count the committed bytes of the data that follows and
// whose bits 30 and 31 are RB_MISSED_STORED and RB_MISSED_EVENTS, then the
// data from byte 16: kernel/trace/ring_buffer.c:339-350), and the data is
// records, each a u32 header of type_len (5 bits) and time_delta (27 bits)
// followed by what type_len says (include/linux/ring_buffer.h:17-62,
// ring_buffer.c:208-247). x86_64 and little-endian only: the layout of a
// 32-bit host differs (the commit word is 4 bytes).
#ifndef TEST_QEMU_FLIGHT_DECODER_H_
#define TEST_QEMU_FLIGHT_DECODER_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// One data event: its timestamp (the counter clock's value when the page was
// read from the "counter" trace_clock) and its payload, which starts with the
// 8-byte struct trace_entry (a u16 type, a u8 of flags, a u8 of preempt count,
// an int pid) and ends with the alignment slack the writer left.
struct FlightEvent {
  uint64_t timestamp = 0;
  std::string payload;
};

struct FlightPage {
  uint64_t time_stamp = 0;  // the page's own time stamp
  bool missed_events = false;  // RB_MISSED_EVENTS: the ring lost events
  // The count of lost events, when the kernel stored it after the data
  // (RB_MISSED_STORED); 0 when it is not stored.
  uint64_t missed_count = 0;
  std::vector<FlightEvent> events;
};

// Decodes one page as `trace_pipe_raw` returned it. An error is a page the
// format does not allow: shorter than its header, a commit count past its end,
// a record that runs past the committed bytes.
absl::StatusOr<FlightPage> DecodeFlightPage(std::string_view page);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_DECODER_H_
