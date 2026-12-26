// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One static binary under two names, put by uml_runner.cc over the QEMU
// initramfs so that guest/init runs unchanged on User-Mode Linux:
// /init links /dev/vd<letter> to each /dev/ubd<letter> (the tests name
// virtio-blk's disks) and runs the guest's init, at /init.qemu; /bin/reboot
// powers off, because guest/init's `reboot -f` would restart the UML kernel
// and reboot(2) with POWER_OFF ends the process with status 0. /init also
// prints a marker line, so that the runner can tell a second boot.
#include <bits/time.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/null_terminated_span.h"
#include "test/qemu/uml_boot_marker.h"
#include "test/qemu/uml_start.h"

namespace {

constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr int kClockReads = 1000;
constexpr std::size_t kRandomBytes = 16;

// The nanoseconds `clock` reads, or why it could not be read.
absl::StatusOr<std::int64_t> NowNs(int clock) {
  absl::StatusOr<timespec> now = dcfs::syscalls::clock_gettime(clock);
  if (!now.ok()) return now.status();
  return (static_cast<std::int64_t>(now->tv_sec) * kNsPerSecond) + now->tv_nsec;
}

absl::StatusOr<std::string> ReadCmdline() {
  return dcfs::ReadFileToString("/proc/cmdline");
}

// The first kRandomBytes bytes /dev/urandom gives.
std::string RandomBytes() {
  std::string bytes(kRandomBytes, '\0');
  absl::StatusOr<dcfs::FileDescriptor> fd =
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, "/dev/urandom", O_RDONLY);
  if (!fd.ok()) {
    absl::FPrintF(stderr, "uml_guest: /dev/urandom: %v\n", fd.status());
    return bytes;
  }
  absl::StatusOr<std::size_t> got =
      dcfs::BackingRead(*fd, bytes.data(), bytes.size());
  if (!got.ok()) {
    absl::FPrintF(stderr, "uml_guest: /dev/urandom: %v\n", got.status());
  }
  return bytes;
}

// In a guest booted with kUmlEndPinsWord: prints the pins (UmlEndPinLines):
// the test's script and the guest's init have ended, so everything the
// daemon did is in the clock and the kernel's random stream. A value it
// cannot read is said on stderr and prints nothing: the runner then fails
// the pins' rows as missing.
void PrintEndPins() {
  absl::StatusOr<std::string> cmdline = ReadCmdline();
  if (!cmdline.ok()) {
    absl::FPrintF(stderr, "uml_guest: %s\n",
                  dcfs::UmlUnknownRefusal("the kernel command line",
                                          cmdline.status().ToString()));
    return;
  }
  if (!absl::StrContains(*cmdline, dcfs::kUmlEndPinsWord)) return;
  absl::StatusOr<std::int64_t> real = NowNs(CLOCK_REALTIME);
  if (!real.ok()) {
    absl::FPrintF(
        stderr, "uml_guest: %s\n",
        dcfs::UmlUnknownRefusal("the clock", real.status().ToString()));
    return;
  }
  std::string lines =
      dcfs::UmlEndPinLines(*real, dcfs::UmlFnv63(RandomBytes()));
  if (std::setvbuf(stdout, nullptr, _IONBF, 0) != 0) {
    absl::FPrintF(stderr, "uml_guest: setvbuf failed\n");
  }
  absl::FPrintF(stdout, "%s", lines);
}

int PowerOff() {
  PrintEndPins();
  // The console's write may have met a full host pipe (EAGAIN): UML keeps
  // those bytes in the line's buffer (arch/um/drivers/line.c, line_write) and
  // writes them when the pipe is writable again, and powering off drops what
  // is still there (kernel/reboot.c runs the exit calls, which close the
  // channels without flushing the line). tcdrain waits for the tty's own
  // count of unsent bytes (line_chars_in_buffer) to reach zero, woken by that
  // write interrupt: an event, which a sleep under time travel is not (it
  // jumps over its time without waiting for the host). Not a tty: no wait.
  tcdrain(STDOUT_FILENO);
  sync();
  absl::FPrintF(stderr, "reboot: %v\n", dcfs::Reboot(RB_POWER_OFF));
  return 1;
}

// A mount that was already there (EBUSY) is fine: devtmpfs is one instance.
// proc is not: it mounts a new instance each time and the second stacks, so
// /init unmounts its own before it starts the guest's init, which mounts it
// again (a UML guest has one proc mount).
void Mount(std::string_view type, std::string_view target) {
  std::string type_name(type);
  std::string target_name(target);
  if (mount(type_name.c_str(), target_name.c_str(), type_name.c_str(), 0,
            nullptr) != 0 &&
      errno != EBUSY) {
    absl::FPrintF(stderr, "uml_guest: %v\n",
                  absl::ErrnoToStatus(errno, "mount " + target_name));
  }
}

// Sleeps to kUmlStartNs; "" or the refusal.
std::string SleepToTheStart() {
  absl::StatusOr<std::int64_t> boot = NowNs(CLOCK_MONOTONIC);
  if (!boot.ok()) {
    return dcfs::UmlUnknownRefusal("the clock", boot.status().ToString());
  }
  if (std::string refusal = dcfs::UmlStartRefusal(*boot); !refusal.empty()) {
    return refusal;
  }
  std::int64_t wait = dcfs::kUmlStartNs - *boot;
  timespec duration = {.tv_sec = wait / kNsPerSecond,
                       .tv_nsec = wait % kNsPerSecond};
  absl::Status slept = dcfs::syscalls::nanosleep(duration);
  if (!slept.ok()) return absl::StrCat("sleeping to the start: ", slept);
  absl::StatusOr<std::int64_t> landed = NowNs(CLOCK_MONOTONIC);
  if (!landed.ok()) {
    return dcfs::UmlUnknownRefusal("the clock", landed.status().ToString());
  }
  if (std::string refusal = dcfs::UmlStartLandingRefusal(*landed);
      !refusal.empty()) {
    return refusal;
  }
  // Where the guest's tests read where the start landed (kUmlStartLandedFile).
  absl::Status written = dcfs::WriteStringToFile(dcfs::kUmlStartLandedFile,
                                                 absl::StrCat(*landed, "\n"));
  if (!written.ok()) {
    return absl::StrCat("writing ", dcfs::kUmlStartLandedFile, ": ", written);
  }
  return "";
}

// A thousand reads of the clock move nothing; "" or the refusal.
std::string CheckClockStandsStill() {
  absl::StatusOr<std::int64_t> first = NowNs(CLOCK_MONOTONIC);
  absl::StatusOr<std::int64_t> last = first;
  for (int i = 0; i < kClockReads && last.ok(); ++i) {
    last = NowNs(CLOCK_MONOTONIC);
  }
  if (!first.ok() || !last.ok()) {
    return dcfs::UmlUnknownRefusal(
        "the clock", (first.ok() ? last : first).status().ToString());
  }
  return dcfs::UmlClockRefusal(*first, *last);
}

// In a time-travel=ext guest: sleeps to kUmlStartNs (an idle guest, so the
// controller moves the clock to exactly that instant), refuses a boot that
// ran past it, a wake outside the slack after it, and a clock that moves when
// read (a thousand reads cost nothing). Returns false, having said why, to
// end the boot. Whatever it cannot read is a refusal: a guest that cannot
// tell what it is must not start at an arbitrary phase.
bool StartAtFixedInstant() {
  absl::StatusOr<std::string> cmdline = ReadCmdline();
  std::string refusal;
  if (!cmdline.ok()) {
    refusal = dcfs::UmlUnknownRefusal("the kernel command line",
                                      cmdline.status().ToString());
  } else if (!absl::StrContains(*cmdline, dcfs::kUmlTimeTravelExtWord)) {
    return true;
  }
  if (refusal.empty()) refusal = SleepToTheStart();
  if (refusal.empty()) refusal = CheckClockStandsStill();
  if (!refusal.empty()) absl::FPrintF(stderr, "uml_guest: %s\n", refusal);
  return refusal.empty();
}

int Init(std::vector<std::string> args,
         const std::vector<std::string> &environment) {
  // The runner fails a guest whose /init runs twice (the kernel restarted
  // itself: uml_verdict.h, kUmlBootMarker). A line of its own, before any
  // other.
  std::string_view marker = dcfs::kUmlBootMarker;
  std::string line = std::string(marker) + "\n";
  absl::StatusOr<std::size_t> written = dcfs::BackingWrite(
      dcfs::BorrowedFd(STDOUT_FILENO).get(), line.data(), line.size());
  if (!written.ok()) {
    absl::FPrintF(stderr, "uml_guest: marker: %v\n", written.status());
  }
  Mount("devtmpfs", "/dev");
  Mount("proc", "/proc");
  if (!StartAtFixedInstant()) return 1;
  for (char letter = 'a'; letter <= 'z'; ++letter) {
    std::string disk = std::string("/dev/ubd") + letter;
    if (access(disk.c_str(), F_OK) != 0) continue;
    std::string link = std::string("/dev/vd") + letter;
    std::string target = std::string("ubd") + letter;
    if (symlink(target.c_str(), link.c_str()) != 0 && errno != EEXIST) {
      absl::FPrintF(stderr, "uml_guest: %v\n",
                    absl::ErrnoToStatus(errno, "symlink " + link));
    }
  }
  // guest/init mounts its own proc; this one would stack under it.
  if (absl::Status unmounted = dcfs::BackingUmount2("/proc", 0);
      !unmounted.ok()) {
    absl::FPrintF(stderr, "uml_guest: umount /proc: %v\n", unmounted);
    return 1;
  }
  args[0] = "/init.qemu";
  absl::Status status = dcfs::syscalls::execve("/init.qemu", args, environment);
  absl::FPrintF(stderr, "uml_guest: exec /init.qemu: %v\n", status);
  return 1;
}

}  // namespace

int main(int argc, char **argv, char **envp) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view name = args[0];
  std::size_t slash = name.rfind('/');
  std::string_view base =
      slash == std::string_view::npos ? name : name.substr(slash + 1);
  if (base == "reboot") return PowerOff();
  // guest/init's finish() runs this by its path: the shell would run its own
  // reboot applet (a restart of the UML kernel) for the name.
  std::vector<std::string> environment = {"DCFS_REBOOT=/bin/reboot"};
  for (std::string_view entry : dcfs::NullTerminatedSpan(envp)) {
    environment.emplace_back(entry);
  }
  return Init(std::vector<std::string>(args.begin(), args.end()), environment);
}
