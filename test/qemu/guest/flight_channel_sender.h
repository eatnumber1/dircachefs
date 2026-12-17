// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the flight recorder's channel tests share
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1): open the first
// virtconsole port (hvc0) in raw mode, send the pattern of
// test/qemu/flight_channel_pattern.h through it and wait for the output to
// drain. The write itself spins for the host's acknowledgement on a console
// port (virtio_console.c:636-638), so the bytes are in QEMU's file when it
// returns; tcdrain waits until hvc's output buffer is empty
// (hvc_console.c:599-606), which matters only on hvc's retry path (:481-484).
// TCGETS and TCSETS take libc's struct termios because the kernel's struct is a
// prefix of it on x86_64, and TCSBRK with 1 is tcdrain(3).
#ifndef TEST_QEMU_GUEST_FLIGHT_CHANNEL_SENDER_H_
#define TEST_QEMU_GUEST_FLIGHT_CHANNEL_SENDER_H_

#include <asm-generic/ioctls.h>
#include <fcntl.h>
#include <termios.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "test/qemu/flight_channel_pattern.h"

namespace dcfs {

// The first virtconsole port is hvc0 (the kernel console is ttyS0).
inline constexpr std::string_view kFlightPort = "/dev/hvc0";

inline absl::StatusOr<FileDescriptor> OpenFlightPort() {
  ASSIGN_OR_RETURN(FileDescriptor port,
                   backing::BackingOpenat(DirFd::Cwd(), kFlightPort,
                                          O_WRONLY | O_NOCTTY, 0));
  struct termios tio = {};
  RETURN_IF_ERROR(backing::BackingIoctl(port, TCGETS, &tio).status());
  cfmakeraw(&tio);
  RETURN_IF_ERROR(backing::BackingIoctl(port, TCSETS, &tio).status());
  return port;
}

// Waits until the port's output has drained (tcdrain(3), TCSBRK with 1).
inline absl::Status DrainFlightPort(const FileDescriptor &port) {
  return backing::BackingIoctl(port, TCSBRK, 1).status();
}

// Sends the whole pattern through `port`, then waits for the output to drain.
inline absl::Status SendPatternAndDrain(const FileDescriptor &port) {
  std::string pattern = FlightPattern(kFlightPatternBytes);
  size_t done = 0;
  while (done < pattern.size()) {
    ASSIGN_OR_RETURN(size_t written,
                     backing::BackingWrite(port, pattern.data() + done,
                                           pattern.size() - done));
    done += written;
  }
  return DrainFlightPort(port);
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FLIGHT_CHANNEL_SENDER_H_
