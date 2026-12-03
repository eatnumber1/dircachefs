// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host's verdict on a flight recorder stream
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.2, "When kept"): what the
// file the virtconsole chardev wrote must hold for the run to have an answer.
#ifndef TEST_QEMU_FLIGHT_RECORDER_CHECK_H_
#define TEST_QEMU_FLIGHT_RECORDER_CHECK_H_

#include <string_view>

#include "absl/status/status.h"

namespace dcfs::testonly {

// Ok when the stream has a setup record with a uname and a cpus count, a stats
// record with every counter of each of the setup's CPUs, is not cut, holds at
// least one event, has for each CPU as many decoded events as that CPU's
// read_events, says no event was missed, and has dropped, overrun,
// commit_overrun and entries (what the ring still holds after the last drain)
// all 0 everywhere. Otherwise InvalidArgument, naming
// every one of those that failed, separated by "; ". A counter that is missing
// or is not a decimal number is a failure, never a zero.
absl::Status CheckRecorderStream(std::string_view bytes);

// Ok when CheckRecorderStream-style decoding of `bytes` finds, for each CPU
// 0..cpus-1, the markers "flight-cpuC-NNNNNN"
// (test/qemu/guest/flight_recorder.h has how many) for NNNNNN = 0..per_cpu-1,
// each once, in counter order, and each on the CPU its text names. Otherwise
// InvalidArgument naming the first failure of each CPU. It does not check the
// stream's records: CheckRecorderStream does.
absl::Status CheckMarkers(std::string_view bytes, int cpus, int per_cpu);

// Ok when the stream of a run that was killed (QEMU ended by --kill-on or the
// time limit, so the recorder never stopped) has a setup record, no stats
// record, and an event whose payload holds `comm`: the hung task's
// sched_switch, whose prev_comm or next_comm is its name. Whole frames count
// and a frame cut by the kill is ignored. Otherwise InvalidArgument naming
// every one of those that failed, separated by "; ".
absl::Status CheckKilledStream(std::string_view bytes, std::string_view comm);

// Ok when the stream is empty: the check of a guest whose recorder was made to
// fail (dcfs_flight_recorder=fail, test/qemu/guest/flight_recorder.cc), which
// must have sent nothing.
absl::Status CheckNoRecorderStream(std::string_view bytes);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_RECORDER_CHECK_H_
