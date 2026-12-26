// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/wipe_world.h"

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>
#include <sys/types.h>

#include <csignal>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

absl::Status RemoveIfThere(const std::string &path) {
  absl::Status removed = BackingUnlinkat(DirFd::Cwd(), path, 0);
  return absl::IsNotFound(removed) ? absl::OkStatus() : removed;
}

std::string Under(std::string_view root, std::string_view rel) {
  return absl::StrCat(root, rel.empty() ? "" : "/", rel);
}

}  // namespace

WipeWorld::WipeWorld(std::string dir, std::string source)
    : dir_(std::move(dir)), source_(std::move(source)) {}

absl::StatusOr<std::unique_ptr<WipeWorld>> WipeWorld::Create(
    const std::string &dir, const std::string &source) {
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat(dir, "/mnt")));
  std::unique_ptr<WipeWorld> world(new WipeWorld(dir, source));
  RETURN_IF_ERROR(world->StartDaemon());
  return world;
}

std::string WipeWorld::Source(std::string_view rel) const {
  return Under(source_, rel);
}
std::string WipeWorld::Mount(std::string_view rel) const {
  return Under(absl::StrCat(dir_, "/mnt"), rel);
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

absl::Status WipeWorld::WipeCache() {
  for (std::string_view suffix : {"", "-wal", "-shm"}) {
    RETURN_IF_ERROR(RemoveIfThere(absl::StrCat(dir_, "/cache.db", suffix)));
  }
  return absl::OkStatus();
}

absl::Status WipeWorld::StartDaemon() {
  RETURN_IF_ERROR(RemoveIfThere(Counters()));
  RETURN_IF_ERROR(CountInto(Counters()));
  ASSIGN_OR_RETURN(
      mount_, DcfsMount::Start({.source = Source(),
                                .mountpoint = Mount(),
                                .cache_db = absl::StrCat(dir_, "/cache.db")}));
  return absl::OkStatus();
}

absl::Status WipeWorld::Restart(StopHow how, bool wipe) {
  RETURN_IF_ERROR(Stop(how));
  if (wipe) RETURN_IF_ERROR(WipeCache());
  return StartDaemon();
}

}  // namespace dcfs
