// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One static binary under two names, put by uml_runner.cc over the QEMU
// initramfs so that guest/init runs unchanged on User-Mode Linux:
// /init links /dev/vd<letter> to each /dev/ubd<letter> (the tests name
// virtio-blk's disks) and runs the guest's init, at /init.qemu; /bin/reboot
// powers off, because guest/init's `reboot -f` would restart the UML kernel
// and reboot(2) with POWER_OFF ends the process with status 0. /init also
// prints a marker line, so that the runner can tell a second boot.
#include <sys/mount.h>
#include <sys/reboot.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "dcfs/syscalls_process.h"
#include "test/qemu/uml_boot_marker.h"

namespace {

int PowerOff() {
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
  reboot(RB_POWER_OFF);
  std::perror("reboot");
  return 1;
}

// A mount that was already there (EBUSY) is fine: the guest init mounts them
// again, and devtmpfs is one instance.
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

int Init(std::vector<std::string> args,
         const std::vector<std::string> &environment) {
  // The runner fails a guest whose /init runs twice (the kernel restarted
  // itself: uml_verdict.h, kUmlBootMarker). A line of its own, before any
  // other.
  std::string_view marker = dcfs::kUmlBootMarker;
  std::string line = std::string(marker) + "\n";
  if (write(1, line.data(), line.size()) < 0) {
    std::perror("uml_guest: marker");
  }
  Mount("devtmpfs", "/dev");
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
  args[0] = "/init.qemu";
  absl::Status status = dcfs::syscalls::execve("/init.qemu", args, environment);
  absl::FPrintF(stderr, "uml_guest: exec /init.qemu: %v\n", status);
  return 1;
}

}  // namespace

int main(int argc, char **argv, char **envp) {
  std::string_view name = argv[0];
  std::size_t slash = name.rfind('/');
  std::string_view base =
      slash == std::string_view::npos ? name : name.substr(slash + 1);
  if (base == "reboot") return PowerOff();
  // guest/init's finish() runs this by its path: the shell would run its own
  // reboot applet (a restart of the UML kernel) for the name.
  std::vector<std::string> environment = {"DCFS_REBOOT=/bin/reboot"};
  for (; *envp != nullptr; ++envp) environment.emplace_back(*envp);
  return Init(std::vector<std::string>(argv, argv + argc), environment);
}
