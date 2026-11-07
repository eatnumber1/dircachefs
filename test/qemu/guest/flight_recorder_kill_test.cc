// SPDX-License-Identifier: MIT
// The flight recorder in a guest that is killed
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.2): a child takes the name
// dcfs-hung and blocks in a read nobody answers, the test waits until the
// kernel shows it asleep, prints a marker and blocks; run-qemu.sh (--kill-on)
// kills QEMU at the marker, as it does a run that hit its time limit, and the
// host check (flight_recorder_killed_check, flight_recorder_check.h) wants the
// file the recorder had streamed by then: the setup record and the hung task's
// sched_switch, and no stats record, because the recorder never stopped.
#include <fcntl.h>
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/socket.h>

#include <cstdio>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The exit status of a child whose exec failed (the shell's 127).
constexpr int kExecFailed = 127;
// How many flushes before the kill: the first lets the child run to its block,
// the later ones send what that caused (the note's Outcome and cause).
constexpr int kFlushRounds = 5;

// `flight_recorder flush` (test/qemu/guest/flight_recorder.cc) in a child,
// waited for.
absl::Status RunFlush() {
  ASSIGN_OR_RETURN(pid_t flusher, syscalls::fork());
  if (flusher == 0) {
    syscalls::execv(testonly::kFlightRecorderProgram,
                    {{std::string(testonly::kFlightRecorderProgram), "flush"}})
        .IgnoreError();
    syscalls::_exit(kExecFailed);
  }
  int status = 0;
  ASSIGN_OR_RETURN(pid_t reaped, syscalls::waitpid(flusher, &status, 0));
  if (reaped != flusher || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return absl::InternalError("flight_recorder flush failed");
  }
  return absl::OkStatus();
}

TEST(FlightRecorderKillTest, AHungTaskIsInTheFileOfAKilledRun) {
  ASSERT_THAT(testonly::ReadFileToString(testonly::kFlightRecorderPidFile),
              IsOk())
      << "init did not start the recorder";
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[mine, other] = pair;
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    mine.Close().IgnoreError();
    // A name that did not take would leave the file without the event, as a
    // flake would: the child ends at once instead (the parent still holds the
    // pair's other end, so its read then waits for the test's time limit).
    auto comm = backing::Openat(DirFd::Cwd(), "/proc/self/comm", O_WRONLY);
    if (!comm.ok() || !backing::Write(*comm, testonly::kFlightHungComm.data(),
                                      testonly::kFlightHungComm.size())
                           .ok()) {
      syscalls::_exit(1);
    }
    // Named: tell the parent, then block in a read nobody answers.
    char byte = 'r';
    backing::Write(other, &byte, 1).IgnoreError();
    backing::Read(other, &byte, 1).IgnoreError();  // blocks until killed
    syscalls::_exit(0);
  }
  char named = 0;
  ASSERT_THAT(backing::Read(mine, &named, 1), IsOkAndHolds(sizeof(named)));
  // Everything the recorder holds goes to the host before the kill: the
  // recorder wakes only when its rings pass the poll watermark, so without
  // this a killed run's file lacks the newest events (3 runs in 30). The child
  // has left the one vCPU by now (it wrote its name before its byte), so its
  // switch is in the ring; later flushes send the switches the first one
  // caused.
  for (int round = 0; round < kFlushRounds; ++round) {
    ASSERT_THAT(RunFlush(), IsOk());
  }
  ASSERT_GT(std::printf("%.*s\n",
                        static_cast<int>(testonly::kFlightKillMarker.size()),
                        testonly::kFlightKillMarker.data()),
            0);
  ASSERT_EQ(std::fflush(stdout), 0);
  // The host kills QEMU now; a pause that returns would be a pass.
  while (true) {
    syscalls::pause().IgnoreError();
  }
}

}  // namespace
}  // namespace dcfs
