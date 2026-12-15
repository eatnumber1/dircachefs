// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two calls run-qemu.sh makes of a flight check binary (--flight-check):
// `--qemu-args LOG` prints the QEMU arguments of the channel, `--check LOG`
// hands the boot's file to the binary's check. The file is flight.raw beside
// serial.log, else flight-STEM.raw (QEMU's file chardev truncates on open, so
// a multi-boot test needs one per boot); a LOG with no STEM is a usage error
// (exit 2). The logic is C++ because run-qemu.sh is capped
// (docs/rules/style/cpp-over-shell.md).
#ifndef TEST_QEMU_FLIGHT_CHECK_MAIN_H_
#define TEST_QEMU_FLIGHT_CHECK_MAIN_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs::testonly {

// What a binary says of the bytes of its boot's file: the line to print when
// they are what the guest was to send, or the failure (its message is printed,
// and the exit status is 1).
using FlightFileCheck =
    absl::FunctionRef<absl::StatusOr<std::string>(std::string_view bytes)>;

// The whole of main() of a flight check binary named `program` (the prefix of
// its lines on stderr and stdout).
// `args` is main's argv, the program's name first.
int RunFlightCheck(std::string_view program,
                   std::span<const std::string_view> args,
                   FlightFileCheck check);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_CHECK_MAIN_H_
