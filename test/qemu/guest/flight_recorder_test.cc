// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The flight recorder in a guest
// (docs/plan/notes/kernel-tracing-2026-10-31.md): init started the recorder
// before this test, which only writes markers to its trace_marker from each of
// the two vCPUs. Init stops the recorder at the end and the host check
// (flight_recorder_markers_check, flight_recorder_check.h) decides on the file:
// every marker of each CPU, in order, on that CPU, and nothing left in the
// rings after the last drain. The test cannot see the file: it shows the
// recorder was running and accepted the markers.
#include "test/qemu/guest/flight_recorder.h"

#include <fcntl.h>
#include <sched.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

absl::Status WriteMarkers(int cpu) {
  cpu_set_t mask;
  CPU_ZERO(&mask);
  CPU_SET(cpu, &mask);
  RETURN_IF_ERROR(syscalls::sched_setaffinity(0, mask));
  ASSIGN_OR_RETURN(
      FileDescriptor marker,
      backing::Openat(DirFd::Cwd(), testonly::Path("trace_marker"), O_WRONLY));
  for (int i = 0; i < testonly::kFlightMarkersPerCpu; ++i) {
    std::string text = absl::StrFormat("flight-cpu%d-%06d\n", cpu, i);
    RETURN_IF_ERROR(backing::Write(marker, text.data(), text.size()).status());
  }
  return absl::OkStatus();
}

TEST(FlightRecorderTest, MarkersOfEveryCpuAreWrittenWhileTheRecorderRuns) {
  ASSERT_THAT(testonly::ReadFileToString(testonly::kFlightRecorderPidFile),
              IsOk())
      << "init did not start the recorder (is /dev/hvc0 there, and "
         "dcfs_flight_recorder unset?)";
  for (int cpu = 0; cpu < testonly::kFlightMarkerCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu), IsOk());
  }
}

}  // namespace
}  // namespace dcfs
