// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/as_caller.h"

#include <linux/capability.h>
#include <sys/types.h>

#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/ret_check.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/exit_status.h"

namespace dcfs {

absl::StatusOr<std::vector<gid_t>> GetGroups() {
  // Counted once and read once: getgroups(2) fails with EINVAL if the list
  // has grown past the buffer, which only this thread's own credential change
  // can make happen (getgroups(2), "C library/kernel differences": at the
  // kernel level the group list is a per-thread attribute), and none runs
  // here, so it is reported as it is.
  // Neither count is negative: -1 is the wrapper's error.
  ASSIGN_OR_RETURN(int n, syscalls::getgroups(0, nullptr));
  absl::FixedArray<gid_t> groups(static_cast<size_t>(n));
  ASSIGN_OR_RETURN(int got, syscalls::getgroups(n, groups.data()));
  std::span<const gid_t> read =
      std::span(groups).first(static_cast<size_t>(got));
  return std::vector<gid_t>(read.begin(), read.end());
}

namespace {

// The thread's supplementary groups before a switch, to restore after it.
using SavedGroups = std::vector<gid_t>;

// The one intentional crash in dcfs (russ, 2026-12-17: "I agree, and I permit
// this to be the only place in dcfs with an intentional crash."). A thread
// whose restore of root's credentials failed "is now poison because it's
// running as the wrong user, and must not touch the backing again": this logs
// why, flushes the log sinks and ends the process with _Exit(3) and mount(8)'s
// failure status, as any destructor or atexit function may touch the backing. A
// step fails for root on ENOMEM, or EPERM from a security module or a lost
// capability (Linux v7.3-rc7 kernel/groups.c setgroups, kernel/sys.c setfsuid).
// Read, not pinned: a new errno would exit the mount the same way.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored) {
  LOG(ERROR) << "cannot restore root's filesystem credentials after a "
                "request, exiting at once: "
             << restored;
  // The sinks are stderr, syslog's socket, connected before the mount, and
  // an in-memory sink: the flush touches no file and no SQLite.
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// One step of RestoreRoot, and of the capability steps beside it: one that
// failed leaves the thread with some of the caller's credentials, and every
// later backing syscall would run with them. The credential switch brackets
// one backing syscall (switch, the call, restore), and does no SQLite and
// creates no file while switched, so nothing but the call is made that way.
void ExitIfNotRestored(const absl::Status &restored) {
  if (!restored.ok()) ExitAfterFailedCredentialRestore(restored);
}

// Puts the thread's credentials back after a switch: fsuid, then groups, then
// fsgid. The first step that fails ends the process (ExitIfNotRestored), so
// none after it is tried.
void RestoreRoot(const SavedGroups &groups) {
  ExitIfNotRestored(syscalls::setfsuid(0));
  ExitIfNotRestored(syscalls::setgroups(groups));
  ExitIfNotRestored(syscalls::setfsgid(0));
}

// Switches to `caller`. fsgid and groups go before fsuid so the thread is
// never "the caller" with root's groups (setgroups would work after
// setfsuid too: a nonzero fsuid does not drop CAP_SETGID).
absl::StatusOr<SavedGroups> SwitchTo(const Credentials &caller) {
  RET_CHECK_EQ(syscalls::fsuid(), 0u) << "credential switch already active";
  RET_CHECK_EQ(syscalls::fsgid(), 0u) << "credential switch already active";
  ASSIGN_OR_RETURN(SavedGroups saved, GetGroups());
  absl::Cleanup restore_root = [&saved] { RestoreRoot(saved); };
  RETURN_IF_ERROR(syscalls::setfsgid(caller.gid));
  RETURN_IF_ERROR(syscalls::setgroups(caller.groups));
  RETURN_IF_ERROR(syscalls::setfsuid(caller.uid));
  std::move(restore_root).Cancel();
  return saved;
}

// The effective set for a backing call as `caller`, from `sets` (the thread's
// after the switch), plus `required` (RootCapabilities says a root caller's).
// CAP_SETFCAP stays for every caller: the kernel's own killpriv REMOVEXATTR of
// security.capability comes as the caller (docs/design.md, "Caller
// credentials"). The daemon's permitted set holds every capability
// (RequireFullPrivileges) and never loses one, so capset(2) allows this set.
CapabilitySet CallerEffective(const Credentials &caller,
                              const syscalls::CapabilitySets &sets,
                              CapabilitySet required, RootCapabilities root) {
  if (caller.uid == 0 && root != RootCapabilities::kItsOwn) {
    CapabilitySet effective = CapabilitySet::FromKernel(
        sets.effective.ToKernel() | required.ToKernel());
    if (root == RootCapabilities::kTheDaemonsButItsOwnSysResource &&
        !caller.capabilities.Has(CAP_SYS_RESOURCE)) {
      effective.Remove(CAP_SYS_RESOURCE);
    }
    if (root == RootCapabilities::kTheDaemonsButCapFsetid) {
      effective.Remove(CAP_FSETID);
    }
    if (caller.lacks_cap_fowner) effective.Remove(CAP_FOWNER);
    if (caller.lacks_cap_sys_resource) effective.Remove(CAP_SYS_RESOURCE);
    return effective;
  }
  CapabilitySet effective = CapabilitySet::FromKernel(
      caller.capabilities.ToKernel() | required.ToKernel());
  effective.Add(CAP_SETFCAP);
  return effective;
}

}  // namespace

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  ASSIGN_OR_RETURN(SavedGroups saved, SwitchTo(caller));
  // The kernel keeps the permission bits alone.
  // Pinned: UmaskFactsTest.OnlyThePermissionBitsAreKept
  mode_t saved_umask = syscalls::umask(caller.umask);
  // The thread's sets before the call took a capability out, if it did.
  std::optional<syscalls::CapabilitySets> put_back;
  // The switch back to fsuid 0 raises the filesystem capabilities alone
  // (security/commoncap.c:cap_task_fix_setuid (Linux v7.3-rc7)), so a call that
  // took others out puts the sets read before back first (the switch back needs
  // CAP_SETUID and CAP_SETGID).
  // Pinned: CredentialsFactsTest.AnFsuidMovesTheFilesystemCapabilitiesAlone
  // Pinned: CredentialsFactsTest.AnFsuidNeedsCapSetuidInTheEffectiveSet
  // Pinned: CredentialsFactsTest.AnFsgidAndGroupsNeedCapSetgidInTheEffectiveSet
  absl::Cleanup restore = [&saved, saved_umask, &put_back] {
    syscalls::umask(saved_umask);
    if (put_back.has_value()) {
      ExitIfNotRestored(syscalls::capset(*put_back));
    }
    RestoreRoot(saved);
  };
  if (caller.uid != 0 || caller.lacks_cap_fowner ||
      caller.lacks_cap_sys_resource || root != RootCapabilities::kTheDaemons ||
      required.ToKernel() != 0) {
    ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
    syscalls::CapabilitySets over = sets;
    over.effective = CallerEffective(caller, sets, required, root);
    if (over.effective.ToKernel() != sets.effective.ToKernel()) {
      RETURN_IF_ERROR(syscalls::capset(over));
      if ((sets.effective.ToKernel() & ~over.effective.ToKernel()) != 0) {
        put_back = sets;
      }
    }
  }
  body();
  return absl::OkStatus();
}

}  // namespace dcfs
