// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_PROC_DIR_H_
#define FUSEWIRE_PROC_DIR_H_

#include <sys/types.h>

#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/proc_status.h"

namespace dcfs {

// The daemon's procfs, opened once at startup (Open): what it reads of a
// caller's /proc/<tid> for as long as it runs, through this descriptor and
// never by a "/proc/..." path, which after startup may lead elsewhere (a
// mount over /proc in the daemon's mount namespace;
// docs/rules/style/no-paths-after-startup.md). The reads go through the
// Backing* wrappers. Copies share the one descriptor.
class ProcDir final {
 public:
  // None opened: every read fails with EBADF, as an unreadable /proc does,
  // which leaves a caller no supplementary groups and no capabilities. What
  // a DirCacheFS made with default Options gets.
  ProcDir();

  // Opens /proc (O_PATH: the *at calls beneath it need no more) and reads
  // this process's user namespace through it. FAILED_PRECONDITION unless
  // /proc is procfs (PROC_SUPER_MAGIC) of this pid namespace (its self is
  // this process's pid) and its self/ns/user can be read: dcfs refuses to
  // start rather than read its callers' credentials wrongly or not at all
  // (docs/rules/design/root-required.md).
  static absl::StatusOr<ProcDir> Open();

  // The credentials of thread `tid` (a thread group's leader is its
  // process), from <tid>/task/<tid>/status, which any reader may open (its
  // proc_pid_status entry is mode 0444, with no ptrace check:
  // fs/proc/base.c:tid_base_stuff (Linux v7.3-rc7)). An error if the thread
  // has exited.
  absl::StatusOr<ProcCredentials> ReadCredentials(pid_t tid) const;

  // Whether thread `tid` is a kernel thread (IsKernelThreadStat of
  // <tid>/task/<tid>/stat, which any reader may open). An error if the thread
  // has exited.
  absl::StatusOr<bool> IsKernelThread(pid_t tid) const;

  // Whether thread `tid`, which waits for the reply to a request, waits in a
  // chown of nobody new (IsAChownOfNobodyNew of <tid>/task/<tid>/syscall). It
  // may not have gone to sleep yet: then this waits until it has. False of a
  // thread that is no program's own (ShowsItsOwnSyscallStat). Reading the file
  // needs ptrace attach access to the task, which the daemon has through
  // CAP_SYS_PTRACE unless a security module refuses it; then this fails, as it
  // does for a thread that has exited.
  absl::StatusOr<bool> IsInAChownOfNobodyNew(pid_t tid) const;

  // Whether thread `tid`'s user namespace is this process's: the nsfs inode
  // fstatat(2) of <tid>/task/<tid>/ns/user reaches, against the one Open
  // read (the daemon calls neither setns(2) nor unshare(2), so its own
  // stays). Following that link needs ptrace read access to the task
  // (fs/proc/namespaces.c:proc_ns_get_link), which the daemon has through
  // CAP_SYS_PTRACE (mount.dcfs refuses to start without it:
  // RequireFullPrivileges) unless a security module refuses it
  // (kernel/ptrace.c:__ptrace_may_access (Linux v6.18.68)); then this fails,
  // as it does for a thread that has exited, and FuseRequest vouches for none
  // of the caller's capabilities.
  absl::StatusOr<bool> SharesMyUserNamespace(pid_t tid) const;

  // Whether the user namespace of thread `tid` maps `uid`, or `gid` (ids of
  // this process's namespace, the init one). An inode with both ids mapped
  // there is, with a capability held in that namespace, the kernel's
  // kernel/capability.c:capable_wrt_inode_uidgid (Linux v7.3-rc7). Reads
  // <tid>/task/<tid>/uid_map, or gid_map, which any reader may open.
  absl::StatusOr<bool> MapsUid(pid_t tid, uid_t uid) const;
  absl::StatusOr<bool> MapsGid(pid_t tid, gid_t gid) const;

  // Whether thread `tid`'s mount table lists an overlayfs mounted with an id
  // map (ListsIdmappedOverlay of <tid>/task/<tid>/mountinfo, which any reader
  // may open).
  absl::StatusOr<bool> SeesAnIdmappedOverlay(pid_t tid) const;

  // The two settings as they are now.
  absl::StatusOr<OverflowIds> ReadOverflowIds() const;

  // The mount table of this process's mount namespace
  // (proc_pid_mountinfo(5)).
  absl::StatusOr<std::string> ReadMyMountinfo() const;

  // The descriptor itself, /proc's root (O_PATH), for what the daemon reads
  // of its own process beneath it: its mount table and its start time.
  // Invalid in a default ProcDir.
  const FileDescriptor &fd() const { return *fd_; }

 private:
  ProcDir(absl_nonnull std::shared_ptr<const FileDescriptor> fd,
          dev_t user_namespace_dev, ino_t user_namespace_ino);

  // The whole of the file `name` beneath the descriptor, read to its end.
  absl::StatusOr<std::string> ReadFile(std::string_view name) const;

  // An invalid descriptor in a default ProcDir.
  absl_nonnull std::shared_ptr<const FileDescriptor> fd_;
  // This process's user namespace: the nsfs inode of self/ns/user.
  dev_t user_namespace_dev_ = 0;
  ino_t user_namespace_ino_ = 0;
};

}  // namespace dcfs

#endif  // FUSEWIRE_PROC_DIR_H_
