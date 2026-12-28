// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/wipe_world.h"

#include <fcntl.h>
#include <linux/btrfs.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

#include <csignal>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/process.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

absl::Status RemoveIfThere(const std::string &path) {
  absl::Status removed = BackingUnlinkat(DirFd::kCwd, path, 0);
  return absl::IsNotFound(removed) ? absl::OkStatus() : removed;
}

std::string Under(std::string_view root, std::string_view rel) {
  return absl::StrCat(root, rel.empty() ? "" : "/", rel);
}

}  // namespace

absl::StatusOr<Handle> Handle::Of(const std::string &path) {
  Handle handle;
  handle.get().handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  RETURN_IF_ERROR(
      BackingNameToHandleAt(DirFd::kCwd, path, handle.get(), mount_id));
  return handle;
}

int Handle::OpenOn(const std::string &mount) const {
  absl::StatusOr<FileDescriptor> root =
      BackingOpenat(DirFd::kCwd, mount, O_RDONLY | O_DIRECTORY);
  if (!root.ok()) return StatusToErrno(root.status());
  return StatusToErrno(BackingOpenByHandleAt(*root, get(), O_RDONLY).status());
}

absl::Status MakeSourceWithPlaceholders(const std::string &dir) {
  RETURN_IF_ERROR(MakeSubvolume(dir, "origin"));
  std::string origin = absl::StrCat(dir, "/origin");
  for (std::string_view parent : {"/s1", "/s2"}) {
    RETURN_IF_ERROR(MakeDirectory(absl::StrCat(origin, parent)));
    RETURN_IF_ERROR(MakeSubvolume(absl::StrCat(origin, parent), "n"));
  }
  btrfs_ioctl_vol_args_v2 args = {};
  constexpr std::string_view kName = "src";
  kName.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor from,
                   BackingOpenat(DirFd::kCwd, origin, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

WipeWorld::WipeWorld(std::string dir, std::string source,
                     std::vector<std::string> flags)
    : dir_(std::move(dir)),
      source_(std::move(source)),
      flags_(std::move(flags)) {}

absl::StatusOr<std::unique_ptr<WipeWorld>> WipeWorld::Create(
    const std::string &dir, const std::string &source,
    std::vector<std::string> flags) {
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat(dir, "/mnt")));
  std::unique_ptr<WipeWorld> world(
      new WipeWorld(dir, source, std::move(flags)));
  RETURN_IF_ERROR(world->StartDaemon());
  return world;
}

std::string WipeWorld::Source(std::string_view rel) const {
  return Under(source_, rel);
}
std::string WipeWorld::Mount(std::string_view rel) const {
  return Under(absl::StrCat(dir_, "/mnt"), rel);
}
std::string WipeWorld::CacheDb() const {
  return absl::StrCat(dir_, "/cache.db");
}
std::string WipeWorld::Counters() const {
  return absl::StrCat(dir_, "/counters");
}

absl::Status WipeWorld::Stop(StopHow how) {
  if (how == StopHow::kKilled) return mount_->Crash();
  ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
  RETURN_IF_ERROR(
      WaitForReleases({.counters = Counters(), .mount = Mount(), .pid = pid}));
  RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
  ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return InternalErrorBuilder()
           << "the daemon ended with wait status " << wait_status;
  }
  return RunCommand({"/bin/umount", "-l", Mount()});
}

absl::Status WipeWorld::WipeCache() const {
  for (std::string_view suffix : {"", "-wal", "-shm", "-recorded"}) {
    RETURN_IF_ERROR(RemoveIfThere(absl::StrCat(CacheDb(), suffix)));
  }
  return absl::OkStatus();
}

absl::Status WipeWorld::StartDaemon() {
  RETURN_IF_ERROR(RemoveIfThere(Counters()));
  RETURN_IF_ERROR(CountInto(Counters()));
  ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = Source(),
                                           .mountpoint = Mount(),
                                           .cache_db = CacheDb(),
                                           .flags = flags_}));
  return absl::OkStatus();
}

absl::Status WipeWorld::Restart(StopHow how, bool wipe) {
  RETURN_IF_ERROR(Stop(how));
  if (wipe) RETURN_IF_ERROR(WipeCache());
  return StartDaemon();
}

}  // namespace dcfs
