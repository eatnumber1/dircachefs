// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Taking on the caller's identity for one backing syscall.
//
// dcfs runs as root, but a backing syscall made on behalf of a FUSE request
// must behave as if the caller had made it: a new object must be owned by
// the caller (and get its group from the caller's fsgid, or from a setgid
// parent), chown/utimes/truncate/xattr rules must be decided for the
// caller, and a sticky directory must protect other users' entries from
// it. So the syscalls whose outcome depends on who asks run inside
// AsCaller, which switches the thread's filesystem credentials to the
// caller's for just that syscall -- the approach virtiofsd and nfsd take.
//
// Only the one syscall: never the open_by_handle_at (OpenNode) or /proc
// reopen (ReopenFd) that reaches the object first, nor the phase-3
// probes after it. open_by_handle_at needs CAP_DAC_READ_SEARCH, which the
// kernel removes from the effective set while fsuid is not 0 (together
// with every other filesystem capability: CAP_CHOWN, CAP_DAC_OVERRIDE,
// CAP_FOWNER, CAP_FSETID, CAP_LINUX_IMMUTABLE, CAP_MAC_OVERRIDE, CAP_MKNOD;
// security/commoncap.c:cap_task_fix_setuid (Linux v7.3-rc7); AsCaller raises
// again those of them the caller holds (Credentials::capabilities),
// AsCallerKeepingCapFsetid raises CAP_FSETID again for the calls whose
// removal of setuid and setgid the kernel has already decided, and
// AsCallerWithCapFsetidOf leaves it in the running thread's effective set
// for a chown or an access ACL's set exactly when the caller holds it), and
// restores when it returns to 0. Reaching the object is dcfs's own business
// (identity-checked by OpenNode); what the caller may do to it is the kernel's,
// and default_permissions has the kernel check that on the FUSE side too before
// the request is even sent. Capabilities outside that set the switch leaves, so
// AsCaller takes out those a caller other than root lacks and puts them back
// itself (CallerEffective): CAP_SYS_RESOURCE would give the caller ext4's
// blocks reserved for root and skip quota hard limits, where the native call
// would not. All but CAP_SETFCAP, which the kernel's own killpriv removal of
// security.capability, sent as the caller, needs (no caller's request can
// use it otherwise: the kernel has checked the caller's own for its
// security.capability xattrs on the FUSE side).
//
// The switch is per thread: setfsuid/setfsgid are, and so is the raw
// setgroups system call (glibc's setgroups() is not: it signals every
// thread to apply it process-wide). dcfs serves requests on one thread
// today; with one thread per io_uring queue later, each thread switches
// only itself, so this stays correct as long as a switch never spans a
// suspension point (a co_await) -- AsCaller wraps one synchronous syscall.
//
// The caller's umask (Credentials::umask) is switched to as well, and back
// to 0 (main.cc's) afterwards: the kernel sends the mode of a create
// unmasked (dcfs requests FUSE_CAP_DONT_MASK, which POSIX ACLs need), and
// the backing filesystem applies the umask only where the parent has no
// default ACL. Unlike the credentials, the umask is per process (the
// fs_struct); worker threads will need unshare(CLONE_FS), as virtiofsd
// does. Outside a switch it is whatever it was (0 in the daemon: main.cc).
// Pinned: CredentialsFactsTest.AnFsuidMovesTheFilesystemCapabilitiesAlone
// Pinned: CredentialsFactsTest.IdsAreTheThreadsOwnAndTheUmaskIsTheProcesss
// Pinned: UmaskFactsTest.TheUmaskYieldsToTheParentsDefaultAcl

#ifndef DCFS_AS_CALLER_H_
#define DCFS_AS_CALLER_H_

#include <linux/capability.h>
#include <sys/types.h>

#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "dcfs/disk_wait.h"

namespace dcfs {

// The calling thread's supplementary groups (getgroups(2): counted, then
// read, once each; EINVAL if the list grew in between).
absl::StatusOr<std::vector<gid_t>> GetGroups();

// Whose capabilities a root caller's backing call carries (docs/design.md,
// "Caller credentials"). A check the kernel's FUSE side made before it sent
// the request saw the request's true credentials, which /proc may not show
// (overlayfs acts with its mounter's inside the calling task), so those keep
// the daemon's; a check only the backing makes gets the caller's own, as /proc
// shows them in `caller.capabilities` (FuseRequest::CallerWithItsCapabilities).
// "The daemon's" is without CAP_FOWNER where `caller.lacks_cap_fowner`, and
// without CAP_SYS_RESOURCE where `caller.lacks_cap_sys_resource`.
enum class RootCapabilities {
  // The daemon's: every call but those below.
  kTheDaemons,
  // Its own: the calls whose one check is the caller's capability (FITRIM and
  // a label set: FilesystemIoctlFd; FS_IOC_SHUTDOWN: StopFilesystemFd).
  kItsOwn,
  // The daemon's, but CAP_SYS_RESOURCE only if its own holds it: an
  // FS_IOC_SETFLAGS (FlagsSetFd), whose ownership and immutable checks the
  // kernel made on the FUSE side, and whose journal-data flag only the
  // backing checks.
  kTheDaemonsButItsOwnSysResource,
  // The daemon's without CAP_FSETID (AsCallerWithCapFsetidOf).
  kTheDaemonsButCapFsetid,
};

// Runs `body` (one backing syscall) as `caller`, with its capabilities (`root`
// says a root caller's) and `required`, and switches back to root afterwards.
// If the switch fails, `body` does not run, and what failed is returned; if the
// switch back does, the process ends. `body` changes no credentials: nothing
// that serves a request may call what does (tools/banned_symbols.txt).
//
// One function for every body, so that what as_caller_test shows of it holds
// for each of its users.
absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root, DiskRef<void()> body)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// RunAsCaller of `op`, which returns absl::Status or absl::StatusOr<T>: its
// answer, or what the switch failed with.
template <typename Op>
std::invoke_result_t<Op> AsCallerRaising(const Credentials &caller,
                                         CapabilitySet required,
                                         RootCapabilities root, Op &&op)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::optional<std::invoke_result_t<Op>> answer;
  RETURN_IF_ERROR(RunAsCaller(
      caller, required, root,
      DiskRef<void()>([&answer, &op]()
                          ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                            answer.emplace(std::forward<Op>(op)());
                          })));
  // OK says that the body ran.
  return std::move(answer).value_or(absl::InternalError(""));
}

// AsCallerRaising, requiring nothing.
template <typename Op>
std::invoke_result_t<Op> AsCaller(const Credentials &caller, Op &&op)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return AsCallerRaising(caller, CapabilitySet(), RootCapabilities::kTheDaemons,
                         std::forward<Op>(op));
}

// AsCaller, keeping CAP_FSETID, for a write, fallocate or copy_file_range (and
// a truncate that clears nothing: backing.cc:TruncateAsCaller): their own
// removal of setuid and setgid would decide by the fsuid's capabilities, where
// the kernel has decided by the caller's on the FUSE side (docs/design.md,
// "Caller credentials", "Run as the caller"). AsCallerWithCapFsetidOf runs a
// chown by a caller that holds CAP_FSETID through it too: there the backing
// chown decides, with the caller's capability. CAP_FSETID goes into
// AsCallerRaising's one capset(2).
template <typename Op>
std::invoke_result_t<Op> AsCallerKeepingCapFsetid(const Credentials &caller,
                                                  Op &&op)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  return AsCallerRaising(caller, fsetid, RootCapabilities::kTheDaemons,
                         std::forward<Op>(op));
}

// AsCaller, with CAP_FSETID in the effective set exactly when the caller holds
// it over the inode (Credentials::cap_fsetid_wrt_inode), for a chown or an
// access ACL's set, whose backing removal of setgid asks the fsuid's
// capabilities where the native one asks the caller's (docs/design.md, "Caller
// credentials"). A caller other than root loses it with the switch, unless it
// holds it.
template <typename Op>
std::invoke_result_t<Op> AsCallerWithCapFsetidOf(const Credentials &caller,
                                                 Op &&op)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (caller.cap_fsetid_wrt_inode) {
    return AsCallerKeepingCapFsetid(caller, std::forward<Op>(op));
  }
  return AsCallerRaising(caller, CapabilitySet(),
                         RootCapabilities::kTheDaemonsButCapFsetid,
                         std::forward<Op>(op));
}

}  // namespace dcfs

#endif  // DCFS_AS_CALLER_H_
