// SPDX-License-Identifier: MIT
// The guest flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md,
// S1.2): drains every CPU's trace_pipe_raw of a tracefs instance into the
// FLT1 frames of test/qemu/flight_stream.h on a file descriptor. No threads,
// no blocking read, no timers.
#ifndef TEST_QEMU_GUEST_FLIGHT_READER_H_
#define TEST_QEMU_GUEST_FLIGHT_READER_H_

#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
class FileDescriptor;
}

namespace dcfs::testonly {

struct FlightDrainStats {
  uint64_t frames = 0;  // the frames written to out_fd
  uint64_t bytes =
      0;  // the trace_pipe_raw payload bytes, without the frame headers
  absl::flat_hash_map<int, uint64_t> per_cpu_frames;  // the frames by CPU
};

// The counters of one per_cpu/cpuN/stats file the stats record carries.
struct FlightCpuStats {
  uint64_t read_events = 0;
  uint64_t dropped = 0;
  uint64_t overrun = 0;
  uint64_t commit_overrun = 0;
};

// The CPU numbers of the instance's per_cpu directory, sorted numerically (the
// cpuN list is the instance's, not a constant). An entry that is not "cpuN"
// with N >= 0 is an error.
absl::StatusOr<std::vector<int>> ListFlightCpus(const Tracefs &tracefs);

// Parses the text of per_cpu/cpuN/stats (Documentation/trace/ftrace.rst,
// Linux v6.18.59). A counter that is absent, repeated or not a decimal
// number that fits in 64 bits is an error: a stream whose loss count cannot be
// read has no answer, and must not read as lossless.
absl::StatusOr<FlightCpuStats> ParseFlightCpuStats(std::string_view text);

// Reads every CPU's per_cpu/cpuN/trace_pipe_raw of the instance `tracefs`
// names (the cpuN list is the instance's per_cpu directory, not a constant),
// each with O_NONBLOCK until it answers EAGAIN (no more data now; a read of 0
// bytes is the same), and writes one EncodeFlightFrame(cpu, bytes_read) per
// read to `out_fd` (short writes and EINTR are completed inside; any other
// write error, a closed pipe's EPIPE among them, is the returned status).
absl::Status DrainFlightPages(const Tracefs &tracefs, const FileDescriptor &out,
                              FlightDrainStats *stats);
absl::Status DrainFlightPages(const Tracefs &tracefs, int out_fd,
                              FlightDrainStats *stats);

// Writes a setup record whose text is "uname=<release>\ncpus=<N>\n" with N
// the instance's per_cpu cpuN count. Short writes and EINTR are completed
// inside; any other write error is the returned status.
absl::Status WriteFlightSetupRecord(const Tracefs &tracefs,
                                    const FileDescriptor &out,
                                    std::string_view uname_release);
absl::Status WriteFlightSetupRecord(const Tracefs &tracefs, int out_fd,
                                    std::string_view uname_release);

// Reads each per_cpu/cpuN/stats and writes a stats record whose text is one
// line per CPU: "cpuN read_events=<n> dropped=<n> overrun=<n>
// commit_overrun=<n>\n", the numbers from that file. Short writes and EINTR are
// completed inside; any other write error is the returned status.
absl::Status WriteFlightStatsRecord(const Tracefs &tracefs,
                                    const FileDescriptor &out);
absl::Status WriteFlightStatsRecord(const Tracefs &tracefs, int out_fd);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_FLIGHT_READER_H_
