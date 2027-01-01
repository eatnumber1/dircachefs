// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/mount_programs.h"

// include-cleaner looks for the wait macros in <stdlib.h>, not <sys/wait.h>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {

absl::StatusOr<Outcome> RunAs(std::string_view path,
                              const std::vector<std::string> &argv,
                              ProgramSetting setting) {
  setting.output_ends_with_child = true;
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(path, argv, Capture::kOutput, setting));
  return Outcome{
      .status = WIFEXITED(run.wait_status) ? WEXITSTATUS(run.wait_status) : -1,
      .said = std::move(run.output)};
}

absl::StatusOr<std::vector<Mount>> MountsAt(std::string_view mountpoint) {
  ASSIGN_OR_RETURN(std::string table, ReadMountinfo());
  std::vector<Mount> mounts;
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    // proc_pid_mountinfo(5): ID PARENT MAJOR:MINOR ROOT MOUNTPOINT OPTIONS
    // [TAG...] - TYPE SOURCE SUPER-OPTIONS.
    std::pair<std::string_view, std::string_view> halves =
        absl::StrSplit(line, absl::MaxSplits(" - ", 1));
    std::vector<std::string_view> mount = absl::StrSplit(halves.first, ' ');
    std::vector<std::string_view> filesystem =
        absl::StrSplit(halves.second, ' ');
    constexpr size_t kMountpoint = 4;
    constexpr size_t kOptions = 5;
    if (mount.size() <= kOptions || filesystem.size() < 2) {
      return DataLossErrorBuilder() << "a line of mountinfo: " << line;
    }
    if (mount[kMountpoint] != mountpoint) continue;
    mounts.push_back({.options = absl::StrSplit(mount[kOptions], ','),
                      .type = std::string(filesystem[0]),
                      .source = std::string(filesystem[1])});
  }
  return mounts;
}

namespace {

// Whether `command`, a /proc/PID/cmdline, is that of a mount helper of dcfs,
// which becomes the daemon. A sanitizer's build in a Debian root is run by its
// loader (guest/init, install_dcfs_into).
bool IsDaemon(std::string_view command) {
  std::vector<std::string_view> arguments = absl::StrSplit(command, '\0');
  return arguments.front() == "mount.dcfs" ||
         absl::EndsWith(arguments.front(), "/mount.dcfs") ||
         absl::c_linear_search(arguments, "/usr/local/bin/dcfs.real");
}

}  // namespace

absl::StatusOr<std::vector<Daemon>> Daemons() {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory("/proc"));
  std::vector<Daemon> daemons;
  for (const std::string &name : names) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid)) continue;
    absl::StatusOr<std::string> command =
        ReadFileToString(absl::StrCat("/proc/", name, "/cmdline"));
    int error = CarriedErrno(command.status());
    if (error == ENOENT || error == ESRCH) continue;  // it has ended
    RETURN_IF_ERROR(command.status());
    if (!IsDaemon(*command)) continue;
    absl::StatusOr<FileDescriptor> opened = syscalls::pidfd_open(pid);
    if (CarriedErrno(opened.status()) == ESRCH) continue;  // it has ended
    ASSIGN_OR_RETURN(FileDescriptor pidfd, std::move(opened));
    ASSIGN_OR_RETURN(int ready, syscalls::poll(pidfd, POLLIN, 0));
    if (ready != 0) continue;  // it has ended
    daemons.push_back({.pid = pid, .pidfd = std::move(pidfd)});
  }
  return daemons;
}

absl::Status AwaitExit(const Daemon &daemon) {
  return syscalls::poll(daemon.pidfd, POLLIN, -1).status();
}

absl::StatusOr<bool> Runs(const Daemon &daemon) {
  ASSIGN_OR_RETURN(int ready, syscalls::poll(daemon.pidfd, POLLIN, 0));
  return ready == 0;
}

// The one daemon that runs.
absl::StatusOr<Daemon> TheDaemon() {
  ASSIGN_OR_RETURN(std::vector<Daemon> daemons, Daemons());
  if (daemons.size() != 1) {
    return FailedPreconditionErrorBuilder()
           << daemons.size() << " daemons run, not one";
  }
  return std::move(daemons.front());
}

}  // namespace dcfs
