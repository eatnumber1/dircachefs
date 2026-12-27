// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/credential_calls.h"

#include <linux/capability.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace dcfs {
namespace {

constexpr uint32_t kNoId = UINT32_MAX;
constexpr int kLowWordBits = 32;
constexpr uint32_t kPermissions = 0777;

constexpr uint64_t Bit(int capability) { return uint64_t{1} << capability; }

constexpr uint64_t kEveryCapability = Bit(CAP_LAST_CAP + 1) - 1;
// include/linux/capability.h:CAP_FS_SET
constexpr uint64_t kFilesystemCapabilities =
    Bit(CAP_CHOWN) | Bit(CAP_MKNOD) | Bit(CAP_DAC_OVERRIDE) |
    Bit(CAP_DAC_READ_SEARCH) | Bit(CAP_FOWNER) | Bit(CAP_FSETID) |
    Bit(CAP_LINUX_IMMUTABLE) | Bit(CAP_MAC_OVERRIDE);

bool Holds(const CredentialThread &thread, int capability) {
  return (thread.effective & Bit(capability)) != 0;
}

// Whether the thread may take `id` as its filesystem id: one that it has (its
// other three are 0), or any if it holds `capability`.
bool MayTake(const CredentialThread &thread, uint32_t id, uint32_t has,
             int capability) {
  if (id == kNoId) return false;
  return id == 0 || id == has || Holds(thread, capability);
}

void RequireOwnThread(const __user_cap_header_struct &header) {
  Require(header.version == _LINUX_CAPABILITY_VERSION_3, "capability-version");
  Require(header.pid == 0, "capability-thread");
}

uint64_t Joined(uint32_t low, uint32_t high) {
  return (uint64_t{high} << kLowWordBits | low) & kEveryCapability;
}

}  // namespace

// kernel/sys.c:__sys_setfsuid: the answer is the id before, whether or not the
// call took. security/commoncap.c:cap_task_fix_setuid: the capabilities of
// CAP_FS_SET go with root's id, and come back with it.
int64_t KernelSetFsUid(CredentialThread &thread, uint32_t uid,
                       int64_t refusal) {
  uint32_t before = thread.fsuid;
  if (refusal != 0) return before;
  if (!MayTake(thread, uid, before, CAP_SETUID)) return before;
  if (before == 0 && uid != 0) thread.effective &= ~kFilesystemCapabilities;
  if (before != 0 && uid == 0) {
    thread.effective |= thread.permitted & kFilesystemCapabilities;
  }
  thread.fsuid = uid;
  return before;
}

// kernel/sys.c:__sys_setfsgid
int64_t KernelSetFsGid(CredentialThread &thread, uint32_t gid,
                       int64_t refusal) {
  uint32_t before = thread.fsgid;
  if (refusal != 0) return before;
  if (MayTake(thread, gid, before, CAP_SETGID)) thread.fsgid = gid;
  return before;
}

// kernel/groups.c:SYSCALL_DEFINE2(setgroups)
int64_t KernelSetGroups(CredentialThread &thread, size_t count,
                        const uint32_t *_Nonnull groups, int64_t refusal) {
  Require(count == 1, "one-group");
  if (!Holds(thread, CAP_SETGID)) return -EPERM;
  if (refusal != 0) return refusal;
  if (*groups == kNoId) return -EINVAL;
  thread.group = *groups;
  return 0;
}

// kernel/groups.c:SYSCALL_DEFINE2(getgroups)
int64_t KernelGetGroups(const CredentialThread &thread, int size,
                        uint32_t *_Nullable groups) {
  if (size < 0) return -EINVAL;
  if (size != 0) *groups = thread.group;
  return 1;
}

// kernel/sys.c:SYSCALL_DEFINE1(umask)
uint32_t KernelSetUmask(CredentialThread &thread, uint32_t mask) {
  Require(mask <= kPermissions, "umask-bits");
  uint32_t before = thread.umask;
  thread.umask = mask;
  return before;
}

// kernel/capability.c:SYSCALL_DEFINE2(capget)
int64_t KernelCapGet(const CredentialThread &thread,
                     const __user_cap_header_struct &header,
                     CapabilityWords data) {
  RequireOwnThread(header);
  data.front() = {.effective = static_cast<uint32_t>(thread.effective),
                  .permitted = static_cast<uint32_t>(thread.permitted),
                  .inheritable = 0};
  data.back() = {
      .effective = static_cast<uint32_t>(thread.effective >> kLowWordBits),
      .permitted = static_cast<uint32_t>(thread.permitted >> kLowWordBits),
      .inheritable = 0};
  return 0;
}

// kernel/capability.c:SYSCALL_DEFINE2(capset), which drops what is no
// capability, and security/commoncap.c:cap_capset
int64_t KernelCapSet(CredentialThread &thread,
                     const __user_cap_header_struct &header,
                     ConstCapabilityWords data, int64_t refusal) {
  RequireOwnThread(header);
  Require(Joined(data.front().inheritable, data.back().inheritable) == 0,
          "no-inheritable-capability");
  if (refusal != 0) return refusal;
  uint64_t effective = Joined(data.front().effective, data.back().effective);
  uint64_t permitted = Joined(data.front().permitted, data.back().permitted);
  if ((permitted & ~thread.permitted) != 0) return -EPERM;
  if ((effective & ~permitted) != 0) return -EPERM;
  thread.effective = effective;
  thread.permitted = permitted;
  return 0;
}

}  // namespace dcfs
