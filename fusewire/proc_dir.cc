// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/proc_dir.h"

#include <fcntl.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/context_switches.h"
#include "bedrock/fd.h"
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "fusewire/chown_calls.h"

namespace dcfs {
namespace {

// <tid>/task/<tid>/<leaf>, thread `tid`'s entry `leaf` beneath /proc.
std::string TaskEntry(pid_t tid, std::string_view leaf) {
  return absl::StrCat(tid, "/task/", tid, "/", leaf);
}

// The whole of the file `name` beneath `dir`, read to its end.
absl::StatusOr<std::string> ReadFileBeneath(const FileDescriptor &dir,
                                            std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor file, BackingOpenat(dir, name, O_RDONLY));
  std::string contents;
  // Any size serves: the file is read to its end.
  constexpr size_t kChunk = 4096;
  char buf[kChunk];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, BackingRead(file, buf, sizeof(buf)));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

}  // namespace

ProcDir::ProcDir() : fd_(std::make_shared<const FileDescriptor>()) {}

ProcDir::ProcDir(absl_nonnull std::shared_ptr<const FileDescriptor> fd,
                 dev_t user_namespace_dev, ino_t user_namespace_ino)
    : fd_(std::move(fd)),
      user_namespace_dev_(user_namespace_dev),
      user_namespace_ino_(user_namespace_ino) {}

absl::StatusOr<ProcDir> ProcDir::Open() {
  // By path: at startup, the one time.
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::Cwd(), "/proc", O_PATH | O_DIRECTORY);
  if (!opened.ok()) {
    return FailedPreconditionErrorBuilder()
           << "cannot open /proc, where dcfs reads its callers' credentials: "
           << opened.status();
  }
  FileDescriptor fd = *std::move(opened);
  ASSIGN_OR_RETURN(struct statfs fs, BackingFstatfs(fd), _ << "/proc");
  if (fs.f_type != PROC_SUPER_MAGIC) {
    return FailedPreconditionErrorBuilder()
           << "/proc is not procfs (f_type "
           << absl::StrFormat("%#x", static_cast<uint64_t>(fs.f_type))
           << "): dcfs reads its callers' credentials there";
  }
  // A user namespace is its nsfs inode, which the magic link reaches.
  absl::StatusOr<struct stat> mine = BackingFstatat(fd, "self/ns/user");
  if (!mine.ok()) {
    return FailedPreconditionErrorBuilder()
           << "cannot read /proc/self/ns/user, against which dcfs tells a "
              "caller's user namespace from its own: "
           << mine.status();
  }
  // FUSE sends a caller's pid in the daemon's pid namespace; a /proc of
  // another names other processes by it (russ, 2026-12-11: "Refuse to start
  // unless /proc/self is the daemon's own pid."). self's status shows its pid
  // in each namespace from the /proc's down to its own, so one pid, this
  // one, is the /proc of its own namespace (ParseNsPids); a mere equal
  // number is not, since each level's is allocated apart
  // (kernel/pid.c:alloc_pid (Linux v7.3-rc7)). A kernel without pid
  // namespaces shows none, and has but one.
  absl::StatusOr<std::string> status = ReadFileBeneath(fd, "self/status");
  if (!status.ok()) {
    return FailedPreconditionErrorBuilder()
           << "cannot read /proc/self/status, which tells whether /proc is "
              "this pid namespace's: "
           << status.status();
  }
  absl::StatusOr<std::optional<std::vector<uint32_t>>> parsed =
      ParseNsPids(*status);
  if (!parsed.ok()) {
    return FailedPreconditionErrorBuilder()
           << "/proc/self/status has an NSpid line that is not pids: "
           << parsed.status();
  }
  std::optional<std::vector<uint32_t>> pids = *std::move(parsed);
  auto own = static_cast<uint32_t>(syscalls::getpid());  // a pid is positive
  if (pids.has_value() && (pids->size() != 1 || pids->front() != own)) {
    return FailedPreconditionErrorBuilder()
           << "/proc/self is pid " << absl::StrJoin(*pids, " ")
           << " (its NSpid), not this process's pid " << own
           << " alone: the /proc mounted is not this pid namespace's, and "
              "would name other processes by the pids of dcfs's callers";
  }
  return ProcDir(std::make_shared<const FileDescriptor>(std::move(fd)),
                 mine->st_dev, mine->st_ino);
}

absl::StatusOr<std::string> ProcDir::ReadFile(std::string_view name) const {
  return ReadFileBeneath(*fd_, name);
}

absl::StatusOr<std::string> ProcDir::ReadMyMountinfo() const {
  return ReadFile("self/mountinfo");
}

absl::StatusOr<ProcCredentials> ProcDir::ReadCredentials(pid_t tid) const {
  ASSIGN_OR_RETURN(std::string status, ReadFile(TaskEntry(tid, "status")));
  return ParseProcStatus(status);
}

absl::StatusOr<bool> ProcDir::IsKernelThread(pid_t tid) const {
  ASSIGN_OR_RETURN(std::string stat, ReadFile(TaskEntry(tid, "stat")));
  return IsKernelThreadStat(stat);
}

absl::StatusOr<bool> ProcDir::IsInAChownOfNobodyNew(pid_t tid) const {
  ASSIGN_OR_RETURN(std::string stat, ReadFile(TaskEntry(tid, "stat")));
  ASSIGN_OR_RETURN(bool shown, ShowsItsOwnSyscallStat(stat));
  if (!shown) return false;
  std::optional<ContextSwitches> switches;
  while (true) {
    ASSIGN_OR_RETURN(std::string text, ReadFile(TaskEntry(tid, "syscall")));
    ASSIGN_OR_RETURN(std::optional<ProcSyscall> call, ParseProcSyscall(text));
    if (call.has_value()) return IsAChownOfNobodyNew(*call);
    // It is looked at again once the event is open: a switch from then on ends
    // the wait. A thread that exits is still shown for a while, as "running".
    if (switches.has_value()) {
      ASSIGN_OR_RETURN(bool lives, switches->Await());
      if (!lives) return ErrnoToStatus(ESRCH, "a caller that exits");
    } else {
      ASSIGN_OR_RETURN(ContextSwitches opened, ContextSwitches::Open(tid));
      switches.emplace(std::move(opened));
    }
  }
}

absl::StatusOr<bool> ProcDir::SharesMyUserNamespace(pid_t tid) const {
  ASSIGN_OR_RETURN(struct stat theirs,
                   BackingFstatat(*fd_, TaskEntry(tid, "ns/user")));
  return theirs.st_dev == user_namespace_dev_ &&
         theirs.st_ino == user_namespace_ino_;
}

absl::StatusOr<OverflowIds> ProcDir::ReadOverflowIds() const {
  ASSIGN_OR_RETURN(std::string uid, ReadFile("sys/kernel/overflowuid"));
  ASSIGN_OR_RETURN(std::string gid, ReadFile("sys/kernel/overflowgid"));
  OverflowIds ids;
  RET_CHECK(absl::SimpleAtoi(uid, &ids.uid) && absl::SimpleAtoi(gid, &ids.gid))
      << "kernel.overflowuid is \"" << absl::CEscape(uid)
      << "\" and kernel.overflowgid \"" << absl::CEscape(gid) << "\"";
  return ids;
}

absl::StatusOr<bool> ProcDir::MapsUid(pid_t tid, uid_t uid) const {
  ASSIGN_OR_RETURN(std::string map, ReadFile(TaskEntry(tid, "uid_map")));
  return IdMapMaps(map, uid);
}

absl::StatusOr<bool> ProcDir::MapsGid(pid_t tid, gid_t gid) const {
  ASSIGN_OR_RETURN(std::string map, ReadFile(TaskEntry(tid, "gid_map")));
  return IdMapMaps(map, gid);
}

absl::StatusOr<bool> ProcDir::SeesAnIdmappedOverlay(pid_t tid) const {
  ASSIGN_OR_RETURN(std::string mounts, ReadFile(TaskEntry(tid, "mountinfo")));
  return ListsIdmappedOverlay(mounts);
}

}  // namespace dcfs
