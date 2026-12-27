// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_PROC_STATUS_H_
#define BEDROCK_PROC_STATUS_H_

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"

namespace bedrock {

// What /proc says of a task's credentials: its filesystem uid,
// supplementary groups and effective capabilities (the "Uid:", "Groups:"
// and "CapEff:" lines of /proc/<pid>/task/<tid>/status). These are the
// task's objective (real) credentials, not the ones a kernel caller may be
// acting with for a while (override_creds: nfsd, ksmbd, overlayfs; plan
// step 17.2d), and its capabilities count in its own user namespace only.
struct ProcCredentials {
  uid_t fsuid = 0;
  std::vector<gid_t> groups;
  CapabilitySet cap_effective;
};

// The uid, groups and capabilities in `status`, the contents of a status
// file.
absl::StatusOr<ProcCredentials> ParseProcStatus(std::string_view status);

// The numbers of the "NSpid:" line of `status`, a status file's contents: the
// task's pid in each pid namespace from the reading /proc's down to the
// task's own (task_state, fs/proc/array.c (Linux v7.3-rc7)). nullopt where
// the line is absent, which is a kernel without pid namespaces (the line is
// CONFIG_PID_NS's).
// Pinned: StatusFactsTest.NspidHasAPidForEachNamespace
absl::StatusOr<std::optional<std::vector<uint32_t>>> ParseNsPids(
    std::string_view status);

// Whether `stat`, the contents of a task's stat file, is a kernel thread's:
// PF_KTHREAD (include/linux/sched.h) in its flags (do_task_stat,
// fs/proc/array.c (Linux v7.3-rc7)).
// Pinned: FuseUnderNfsdFactsTest.AFailedCreateLeavesTheNameAbsentForClients
absl::StatusOr<bool> IsKernelThreadStat(std::string_view stat);

// Whether `stat`, as above, is a task's whose syscall file shows the call that
// it makes. A kernel thread makes none, and a worker of an io_uring or of vhost
// (PF_IO_WORKER and PF_USER_WORKER, include/linux/sched.h) shows for life the
// registers that its creator had (kernel/fork.c:copy_process (Linux
// v7.3-rc7)).
// Pinned: CallerSyscallFactsTest.AnIoUringWorkerIsTheOneItsFlagsName
absl::StatusOr<bool> ShowsItsOwnSyscallStat(std::string_view stat);

// How many registers a system call takes its arguments from, on every machine.
inline constexpr size_t kSyscallArguments = 6;

// A system call that a task waits in: its number, in the table of the ABI by
// which the task made it, which is not said, and its arguments. -1 of a task
// that waits in none, as in a page fault.
struct ProcSyscall {
  int64_t number = -1;
  std::array<uint64_t, kSyscallArguments> args = {};
};

// What `text`, the contents of a task's syscall file, says
// (fs/proc/base.c:proc_pid_syscall (Linux v7.3-rc7)); nullopt for "running", a
// task that has not gone to sleep.
// Pinned: CallerSyscallFactsTest.TheCallerOfASetattrIsShownInItsCall
absl::StatusOr<std::optional<ProcSyscall>> ParseProcSyscall(
    std::string_view text);

// Whether `outer_id` is an id of the reader's user namespace that the map
// `map_text` (a uid_map or gid_map file's contents: lines of "inside outside
// count", user_namespaces(7)) maps into its namespace: that is, whether it
// lies in the outside column's range of some line.
absl::StatusOr<bool> IdMapMaps(std::string_view map_text, uint32_t outer_id);

// Whether `mountinfo`, the contents of a task's mountinfo file, lists an
// overlayfs that is mounted with an id map: a line of the type "overlay" with
// "idmapped" among its mount options (proc_pid_mountinfo(5)). It lists the
// mounts of the task's mount namespace below the task's root, no others.
// InvalidArgument for a line without those fields.
// Pinned: BackingCallsFactsTest.MountinfoShowsAnIdMapToWhoeverReachesTheMount
absl::StatusOr<bool> ListsIdmappedOverlay(std::string_view mountinfo);

// Whether this process runs in the init user namespace: its
// /proc/self/ns/user is the nsfs inode USER_NS_INIT_INO
// (include/uapi/linux/nsfs.h:50 (Linux v7.3-rc7); PROC_USER_INIT_INO, the
// same number, since Linux 3.8).
// Pinned: UserNamespaceFactsTest.OnlyTheInitUserNamespaceHasUserNsInitIno
absl::StatusOr<bool> InInitUserNamespace();

// What a stat through an idmapped mount shows for an owner, and for a group,
// that the mount does not map: two settings of the machine
// (kernel.overflowuid and kernel.overflowgid), which may change at any time.
// The defaults are the kernel's (include/linux/highuid.h, Linux v6.18).
// Pinned: FileClockFactsTest.AnUnmappedOwnersAccessTimeDoesNotMove
struct OverflowIds {
  static constexpr id_t kDefault = 65534;
  uid_t uid = kDefault;
  gid_t gid = kDefault;

  // Whether an owner or a group shown so may be one that has no mapping. A
  // mount may map one to that very id too, and no stat tells the two apart.
  bool MayBeOf(uid_t shown_uid, gid_t shown_gid) const {
    return shown_uid == uid || shown_gid == gid;
  }
  bool operator==(const OverflowIds &) const = default;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_PROC_STATUS_H_
