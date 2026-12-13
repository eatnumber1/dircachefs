// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One static binary under two names, put by uml_runner.cc over the QEMU
// initramfs so that guest/init runs unchanged on User-Mode Linux:
// /init links /dev/vd<letter> to each /dev/ubd<letter> (the tests name
// virtio-blk's disks) and runs the guest's init, at /init.qemu; /bin/reboot
// powers off, because guest/init's `reboot -f` would restart the UML kernel
// and reboot(2) with POWER_OFF ends the process with status 0. /init also
// prints a marker line, so that the runner can tell a second boot.
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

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
void Mount(const char *type, const char *target) {
  if (mount(type, target, type, 0, nullptr) != 0 && errno != EBUSY) {
    std::fprintf(stderr, "uml_guest: mount %s: %s\n", target,
                 std::strerror(errno));
  }
}

int Init(char **argv) {
  // The runner fails a guest whose /init runs twice (the kernel restarted
  // itself: uml_verdict.h, kBootMarker). A line of its own, before any other.
  const std::string_view marker = dcfs::uml::kBootMarker;
  const std::string line = std::string(marker) + "\n";
  if (write(1, line.data(), line.size()) < 0) {
    std::perror("uml_guest: marker");
  }
  Mount("devtmpfs", "/dev");
  for (char letter = 'a'; letter <= 'z'; ++letter) {
    const std::string disk = std::string("/dev/ubd") + letter;
    if (access(disk.c_str(), F_OK) != 0) continue;
    const std::string link = std::string("/dev/vd") + letter;
    const std::string target = std::string("ubd") + letter;
    if (symlink(target.c_str(), link.c_str()) != 0 && errno != EEXIST) {
      std::fprintf(stderr, "uml_guest: symlink %s: %s\n", link.c_str(),
                   std::strerror(errno));
    }
  }
  argv[0] = const_cast<char *>("/init.qemu");
  execv("/init.qemu", argv);
  std::perror("uml_guest: exec /init.qemu");
  return 1;
}

}  // namespace

int main(int, char **argv) {
  const std::string_view name = argv[0];
  const std::size_t slash = name.rfind('/');
  const std::string_view base =
      slash == std::string_view::npos ? name : name.substr(slash + 1);
  return base == "reboot" ? PowerOff() : Init(argv);
}
