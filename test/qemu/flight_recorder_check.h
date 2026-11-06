// SPDX-License-Identifier: MIT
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
// read_events, and has dropped=0 everywhere. Otherwise InvalidArgument, naming
// every one of those that failed, separated by "; ". A counter that is missing
// or is not a decimal number is a failure, never a zero.
absl::Status CheckRecorderStream(std::string_view bytes);

// Ok when the stream is empty: the check of a guest whose recorder was made to
// fail (dcfs_flight_recorder=fail, test/qemu/guest/flight_recorder.cc), which
// must have sent nothing.
absl::Status CheckNoRecorderStream(std::string_view bytes);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_RECORDER_CHECK_H_
