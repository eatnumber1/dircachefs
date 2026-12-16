// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The first process of the QEMU boot test's guest (qemu_boot_test.cc): it
// opens the console, prints the kernel's release as uname(2) reports it and
// whether the kernel's BTF (/sys/kernel/btf/vmlinux, what the need kprobes
// reads) is there, and reboots, which `reboot=t` and QEMU's -no-reboot turn
// into QEMU's exit. Linked statically: the guest's initramfs holds this one
// file.
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>

namespace {

// The modes of /dev and of the console's device file.
constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kConsoleMode = 0600;

// The console's device number: the kernel's tty driver, minor 1.
constexpr unsigned kConsoleMajor = 5;
constexpr unsigned kConsoleMinor = 1;

// Makes /dev/console (the kernel's devtmpfs may have made it already) and
// makes it standard input, output and error, so that what this process prints
// goes to the serial port the kernel's console is.
bool OpenConsole() {
  if (mkdir("/dev", kDirectoryMode) != 0 && errno != EEXIST) return false;
  if (mknod("/dev/console", S_IFCHR | kConsoleMode,
            makedev(kConsoleMajor, kConsoleMinor)) != 0 &&
      errno != EEXIST) {
    return false;
  }
  int console = open("/dev/console", O_RDWR);
  if (console < 0) return false;
  return dup2(console, 0) == 0 && dup2(console, 1) == 1 &&
         dup2(console, 2) == 2;
}

// Whether the kernel's BTF is readable: sysfs shows it only for a kernel built
// with DEBUG_INFO_BTF.
bool HasBtf() {
  if (mkdir("/sys", kDirectoryMode) != 0 && errno != EEXIST) return false;
  if (mount("sysfs", "/sys", "sysfs", 0, nullptr) != 0 && errno != EBUSY) {
    return false;
  }
  return access("/sys/kernel/btf/vmlinux", R_OK) == 0;
}

}  // namespace

int main() {
  if (!OpenConsole()) return 1;
  utsname name{};
  if (uname(&name) != 0) {
    std::perror("uname");
    return 1;
  }
  std::printf("QEMU-BOOT-RELEASE [%s]\n", name.release);
  std::printf("QEMU-BOOT-BTF [%s]\n", HasBtf() ? "present" : "absent");
  std::printf("QEMU-BOOT-USERSPACE\n");
  (void)std::fflush(stdout);
  sync();
  reboot(RB_AUTOBOOT);
  std::perror("reboot");
  return 1;
}
