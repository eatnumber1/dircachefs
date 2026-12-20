// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The names the flight recorder (test/qemu/guest/flight_recorder.cc) and the
// guest tests that look at it share.
#ifndef TEST_QEMU_GUEST_FLIGHT_RECORDER_H_
#define TEST_QEMU_GUEST_FLIGHT_RECORDER_H_

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"

namespace dcfs {

// The program (guest/init runs its start and stop; the kill test its flush).
inline constexpr std::string_view kFlightRecorderProgram =
    "/bin/flight_recorder";

// The recorder's pid, written once its setup is done (the stop reads it).
inline constexpr std::string_view kFlightRecorderPidFile =
    "/run/flight_recorder.pid";

// Why the recorder stopped, if it did not stop at a SIGTERM: the line it also
// printed on the console.
inline constexpr std::string_view kFlightRecorderFailureFile =
    "/run/flight_recorder.failed";

// The kernel command-line word (name=value) that says what the recorder does:
// "off" starts none, "fail" starts one that fails at once, so that a test can
// see what a guest does whose recorder failed. Without the word the recorder
// runs in a guest that has the virtio console (kFlightPort).
inline constexpr std::string_view kFlightRecorderWord = "dcfs_flight_recorder";

// The markers flight_recorder_test.cc writes, and the vCPUs it pins them to
// (cpus = 2 in test/qemu/BUILD.bazel): flight_recorder_markers_check wants all
// of them. 300 markers fill several pages: a print event takes about 44 bytes
// of a 4096-byte page (flight_pages_test.cc), so about three pages and a
// partial one.
inline constexpr int kFlightMarkerCpus = 2;
inline constexpr int kFlightMarkersPerCpu = 300;

// The kill test (flight_recorder_kill_test.cc): the name its hung child takes,
// and the line run-qemu.sh kills QEMU on (--kill-on in the test's BUILD rule).
// The name is at most 15 bytes, the length of a task's comm.
inline constexpr std::string_view kFlightHungComm = "dcfs-hung";
inline constexpr std::string_view kFlightKillMarker = "DCFS-FLIGHT-KILL-NOW";

// The filter of the recorder's sched_switch event (events/sched/sched_switch/
// filter). The recorder's own switches are not recorded: each drain makes two
// (it blocks in poll, then runs again), which wake it again, so that a recorder
// that records itself never goes idle (observed with the filter absent: a 3.3
// MB stream from 600 markers). The console driver's thread, khvcd, feeds back
// the same way, so no switch to or from it is recorded. Both exclusions give
// way to the kill test's hung task (kFlightHungComm) leaving the CPU: it blocks
// once and cannot repeat. khvcd running next lost its switch; the recorder
// running next would have dropped it too.
inline std::string FlightSchedSwitchFilter(pid_t self) {
  return absl::StrFormat(
      "prev_comm == \"%s\" || (prev_pid != %d && next_pid != %d && "
      "prev_comm != \"khvcd\" && next_comm != \"khvcd\")",
      kFlightHungComm, self, self);
}

// The pid in the text of kFlightRecorderPidFile: its first line, "PID\nSTART\n"
// (the start time is the second, guest/deadlock.h's HarnessTgids reads it) or
// an older "PID\n"; nullopt for anything else.
inline std::optional<int> RecordedPid(std::string_view text) {
  int pid = 0;
  std::string_view line =
      absl::StripAsciiWhitespace(text.substr(0, text.find('\n')));
  if (!absl::SimpleAtoi(line, &pid)) return std::nullopt;
  return pid;
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FLIGHT_RECORDER_H_
