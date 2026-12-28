// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/dcfs_mount.h"

#include <sys/types.h>

#include <csignal>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartDcfsMount(
    MountSpec spec) {
  // A path as the daemon sees it: below its root, if it has one.
  auto inside = [&spec](const std::string &path) {
    return std::string(absl::StripPrefix(path, spec.root));
  };
  std::string options = absl::StrCat("cache_db=", inside(spec.cache_db),
                                     spec.foreground ? ",foreground" : "");
  for (const std::string &flag : spec.flags) {
    absl::StrAppend(&options, ",", flag);
  }
  for (const std::string &flag : spec.generic_flags) {
    absl::StrAppend(&options, ",", flag);
  }
  std::vector<std::string> argv = spec.run_under;
  if (argv.empty()) argv.emplace_back("mount.dcfs");
  argv.insert(argv.end(), spec.helper_flags.begin(), spec.helper_flags.end());
  argv.emplace_back("-o");
  argv.push_back(std::move(options));
  argv.push_back(inside(spec.source));
  argv.push_back(inside(spec.mountpoint));
  return DaemonMount::Start({.program = spec.run_under.empty()
                                            ? std::string(kDcfsBinary)
                                            : spec.run_under[0],
                             .argv = std::move(argv),
                             .type = "fuse.dcfs",
                             .mountpoint = std::move(spec.mountpoint),
                             .root = std::move(spec.root),
                             .log_to_socket = spec.log_to_socket});
}

absl::Status StopDcfsMount(DaemonMount &mount, std::string_view mountpoint) {
  ASSIGN_OR_RETURN(pid_t pid, mount.Running());
  RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
  ASSIGN_OR_RETURN(int wait_status, mount.Reap());
  if (wait_status != 0) {
    return InternalErrorBuilder() << "the daemon of " << mountpoint
                                  << " ended with wait status " << wait_status;
  }
  return BackingUmount2(mountpoint, 0);
}

absl::Status ForgetCacheFailures() {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   ListDirectory(kDaemonLockDir));
  for (const std::string &name : names) {
    if (!name.ends_with(".failed")) continue;
    RETURN_IF_ERROR(BackingUnlinkat(
        DirFd::kCwd, absl::StrCat(kDaemonLockDir, "/", name), 0));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
