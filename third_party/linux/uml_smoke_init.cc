// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The first process of the User-Mode Linux smoke guest (uml_smoke_test.cc):
// it mounts /proc, writes the files the test checks between marker
// lines to the console, and powers the guest off. Linked statically: the
// guest's root holds this one file.
#include <fcntl.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <system_error>

#include "absl/strings/str_format.h"

namespace {

// The text of errno `error` (strerror(3) is not thread-safe).
std::string ErrorText(int error) {
  return std::generic_category().message(error);
}

// Writes the file at `path` to standard output between marker lines, or the
// reason it could not, so that the test's failure names it.
void Dump(const std::string &path) {
  absl::PrintF("UML-SMOKE-BEGIN %s\n", path);
  std::FILE *file = std::fopen(path.c_str(), "r");
  if (file == nullptr) {
    absl::FPrintF(stderr, "%s: %s\n", path, ErrorText(errno));
  } else {
    for (int byte = std::fgetc(file); byte != EOF; byte = std::fgetc(file)) {
      absl::PrintF("%c", static_cast<char>(byte));
    }
    (void)std::fclose(file);
  }
  absl::PrintF("UML-SMOKE-END %s\n", path);
}

// Whether a child may unshare a user and a PID namespace, as the guest
// tests do (unshare(2)): "ok", or what unshare(2) said. In a child, so that
// pid 1 keeps its own namespaces.
void ProbeNamespaces() {
  absl::PrintF("UML-SMOKE-BEGIN unshare\n");
  (void)std::fflush(stdout);
  pid_t child = fork();
  if (child == 0) {
    if (unshare(CLONE_NEWUSER | CLONE_NEWPID) != 0) {
      absl::PrintF("%s\n", ErrorText(errno));
    } else {
      absl::PrintF("ok\n");
    }
    (void)std::fflush(stdout);
    _exit(0);
  }
  int status = 0;
  if (child < 0 || waitpid(child, &status, 0) != child) {
    absl::PrintF("fork or wait failed: %s\n", ErrorText(errno));
  }
  absl::PrintF("UML-SMOKE-END unshare\n");
}

// Mounts the pseudo file system `type` on `target`, saying why on standard
// error when it cannot.
void MountFileSystem(const std::string &type, const std::string &target) {
  if (mount(type.c_str(), target.c_str(), type.c_str(), 0, nullptr) != 0) {
    absl::FPrintF(stderr, "%s: %s\n", target, ErrorText(errno));
  }
}

}  // namespace

int main() {
  MountFileSystem("proc", "/proc");
  MountFileSystem("sysfs", "/sys");
  Dump("/proc/version");
  Dump("/proc/filesystems");
  Dump("/proc/misc");
  Dump("/proc/devices");
  // A driver's directory in sysfs, by its `uevent` file: opening it is the
  // check (the file is write-only, so the guest's user is refused).
  Dump("/sys/bus/platform/drivers/virtio-uml/uevent");
  Dump("/sys/bus/virtio/drivers/virtio_blk/uevent");
  ProbeNamespaces();
  (void)std::fflush(stdout);
  sync();
  // reboot(2) with POWER_OFF ends the UML process with status 0; pid 1
  // returning would panic the guest instead.
  reboot(RB_POWER_OFF);
  absl::FPrintF(stderr, "reboot: %s\n", ErrorText(errno));
  return 1;
}
