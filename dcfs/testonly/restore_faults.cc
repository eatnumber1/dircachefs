// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes a setfsuid or setfsgid of dcfs's not take (Setfsuid, Setfsgid in
// dcfs/testonly/fs_faults.h).

#include <sys/types.h>

#include <string_view>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/testonly/fs_faults.h"

namespace dcfs {
namespace {

// Only FailedRestoreTest makes the setfsuid and setfsgid wrappers inject.
// //dcfs:dir_cache_fs_failed_restore_test, built with DCFS_FAILED_RESTORE,
// runs it and requires them (the daemon is a forked child there, which
// ends with _Exit: its firings reach the parent in the counters' shared
// page); the targets whose filter leaves it out cannot.
#ifdef DCFS_FAILED_RESTORE
constexpr WrapperScope kRestoreWrapperScope = WrapperScope::kScenario;
constexpr std::string_view kRestoreWrapperReason = "";
#else
constexpr WrapperScope kRestoreWrapperScope = WrapperScope::kOptional;
constexpr std::string_view kRestoreWrapperReason =
    "fires only in FailedRestoreTest, which another target runs";
#endif

}  // namespace

// bedrock::syscalls::setfsuid(uid_t) and setfsgid(gid_t), mangled (as
// BUILD.bazel's SETFSUID and SETFSGID).
absl::Status RealSetfsuid(uid_t uid) asm(
    "__real__ZN7bedrock8syscalls8setfsuidEj");
// External linkage is the point, as WrapSetgroups's.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetfsuid(uid_t uid) asm(
    "__wrap__ZN7bedrock8syscalls8setfsuidEj");
absl::Status WrapSetfsuid(uid_t uid) {
  CredentialFault &fault = Setfsuid();
  if (++fault.calls != fault.fail_at) return RealSetfsuid(uid);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls8setfsuidEj"){kRestoreWrapperScope,
                                             kRestoreWrapperReason};
  calls.Fired();
  return ProducedErrnoToStatus(
      fault.err, absl::StrCat("setfsuid(", uid, ") did not take"));
}

absl::Status RealSetfsgid(gid_t gid) asm(
    "__real__ZN7bedrock8syscalls8setfsgidEj");
// External linkage is the point, as WrapSetgroups's.
// NOLINTNEXTLINE(misc-use-internal-linkage)
absl::Status WrapSetfsgid(gid_t gid) asm(
    "__wrap__ZN7bedrock8syscalls8setfsgidEj");
absl::Status WrapSetfsgid(gid_t gid) {
  CredentialFault &fault = Setfsgid();
  if (++fault.calls != fault.fail_at) return RealSetfsgid(gid);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls8setfsgidEj"){kRestoreWrapperScope,
                                             kRestoreWrapperReason};
  calls.Fired();
  return ProducedErrnoToStatus(
      fault.err, absl::StrCat("setfsgid(", gid, ") did not take"));
}

}  // namespace dcfs
