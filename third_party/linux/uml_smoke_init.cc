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

namespace {

constexpr std::size_t kReadSize = 4096;

// The text of errno `error` (strerror(3) is not thread-safe).
std::string ErrorText(int error) {
  return std::generic_category().message(error);
}

// Writes the file at `path` to standard output between marker lines, or the
// reason it could not, so that the test's failure names it.
void Dump(const std::string &path) {
  std::printf("UML-SMOKE-BEGIN %s\n", path.c_str());
  std::FILE *file = std::fopen(path.c_str(), "r");
  if (file == nullptr) {
    std::perror(path.c_str());
  } else {
    char buffer[kReadSize];
    std::size_t count = std::fread(buffer, 1, sizeof buffer, file);
    while (count > 0) {
      (void)std::fwrite(buffer, 1, count, stdout);
      count = std::fread(buffer, 1, sizeof buffer, file);
    }
    (void)std::fclose(file);
  }
  std::printf("UML-SMOKE-END %s\n", path.c_str());
}

// Whether a child may unshare a user and a PID namespace, as the guest
// tests do (unshare(2)): "ok", or what unshare(2) said. In a child, so that
// pid 1 keeps its own namespaces.
void ProbeNamespaces() {
  std::printf("UML-SMOKE-BEGIN unshare\n");
  (void)std::fflush(stdout);
  pid_t child = fork();
  if (child == 0) {
    if (unshare(CLONE_NEWUSER | CLONE_NEWPID) != 0) {
      std::printf("%s\n", ErrorText(errno).c_str());
    } else {
      std::printf("ok\n");
    }
    (void)std::fflush(stdout);
    _exit(0);
  }
  int status = 0;
  if (child < 0 || waitpid(child, &status, 0) != child) {
    std::printf("fork or wait failed: %s\n", ErrorText(errno).c_str());
  }
  std::printf("UML-SMOKE-END unshare\n");
}

// Mounts the pseudo file system `type` on `target`, saying why on standard
// error when it cannot.
void MountFileSystem(const std::string &type, const std::string &target) {
  if (mount(type.c_str(), target.c_str(), type.c_str(), 0, nullptr) != 0) {
    std::perror(target.c_str());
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
  std::perror("reboot");
  return 1;
}
