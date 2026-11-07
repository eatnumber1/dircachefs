// SPDX-License-Identifier: MIT
// The names the flight recorder (test/qemu/guest/flight_recorder.cc) and the
// guest tests that look at it share.
#ifndef TEST_QEMU_GUEST_FLIGHT_RECORDER_H_
#define TEST_QEMU_GUEST_FLIGHT_RECORDER_H_

#include <string_view>

namespace dcfs::testonly {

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

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_FLIGHT_RECORDER_H_
