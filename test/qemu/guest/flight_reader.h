// SPDX-License-Identifier: MIT
// The guest flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md,
// S1.2): drains every CPU's trace_pipe_raw of a tracefs instance into the
// FLT1 frames of test/qemu/flight_stream.h on a file descriptor. No threads,
// no blocking read, no timers.
#ifndef TEST_QEMU_GUEST_FLIGHT_READER_H_
#define TEST_QEMU_GUEST_FLIGHT_READER_H_

#include <cstdint>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs::testonly {

struct FlightDrainStats {
  uint64_t frames = 0;  // the frames written to out_fd
  uint64_t bytes =
      0;  // the trace_pipe_raw payload bytes, without the frame headers
  absl::flat_hash_map<int, uint64_t> per_cpu_frames;  // the frames by CPU
};

// Reads every CPU's per_cpu/cpuN/trace_pipe_raw of the instance `tracefs`
// names (the cpuN list is the instance's per_cpu directory, not a constant),
// each with O_NONBLOCK until it answers EAGAIN (no more data now; a read of 0
// bytes is the same), and writes one EncodeFlightFrame(cpu, bytes_read) per
// read to `out_fd` (short writes and EINTR are completed inside; any other
// write error, a closed pipe's EPIPE among them, is the returned status).
absl::Status DrainFlightPages(const Tracefs &tracefs, int out_fd,
                              FlightDrainStats *stats);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_FLIGHT_READER_H_
