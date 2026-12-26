// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The C library's side of the credential calls, for the proof of RunAsCaller:
// dcfs's wrappers (bedrock/syscalls.cc) run as they are, and each call of the C
// library that they make goes to the stand-in for the kernel's
// (tools/kernel_proof/credential_calls.h), which is proved against the kernel's
// own code. What the kernel answers as a negative number is -1 and errno here.
//
// Any call but getgroups and umask may be refused, with any errno.

#include <linux/capability.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "tools/kernel_proof/credential_calls.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// What a stand-in asks of its caller, dcfs is proved to give.
void Require(bool condition, const void *absl_nonnull what) {
  Check(condition, what);
}

namespace {

int g_errno __asm__("proof_errno");

constexpr uint32_t kNoId = UINT32_MAX;
constexpr int kMaxErrno = 4095;  // include/linux/err.h:MAX_ERRNO (Linux v6.18)

// 0, or the answer with which the kernel refuses this call.
int64_t AnyRefusal(const void *absl_nonnull name) {
  g_io.last_refused = !Either(name);
  if (!g_io.last_refused) return 0;
  g_io.refused = true;
  return -ENOMEM;
}

// -1 for a refused call, with any errno, whichever the stand-in gives: more
// than the kernel does.
int64_t Answered(int64_t answer) {
  if (answer >= 0) return answer;
  int error = static_cast<int>(Any32("errno"));
  Assume(error > 0 && error <= kMaxErrno);
  g_errno = error;
  return -1;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the C library's (the `__asm__` of each).
int *absl_nonnull ErrnoLocation() __asm__("__errno_location");
int LibcSetFsUid(uid_t uid) __asm__("setfsuid");
int LibcSetFsGid(gid_t gid) __asm__("setfsgid");
int LibcGetGroups(int size, gid_t *absl_nullable list) __asm__("getgroups");
mode_t LibcUmask(mode_t mask) __asm__("umask");
int LibcCapGet(cap_user_header_t absl_nonnull header,
               cap_user_data_t absl_nonnull data) __asm__("capget");
int LibcCapSet(cap_user_header_t absl_nonnull header,
               cap_user_data_t absl_nonnull data) __asm__("capset");
// dcfs makes this call with syscall(2), as the C library's own sets the groups
// of every thread (crux.bzl, SETGROUPS_REWRITE).
int64_t SyscallSetGroups(
    size_t count, const gid_t *absl_nonnull groups) __asm__("proof_setgroups");

int *absl_nonnull ErrnoLocation() { return &g_errno; }

// Of -1 it is how a thread reads its id, which is no step that may fail.
int LibcSetFsUid(uid_t uid) {
  int64_t refusal = uid == kNoId ? 0 : AnyRefusal("setfsuid");
  return static_cast<int>(Answered(KernelSetFsUid(g_io.thread, uid, refusal)));
}

int LibcSetFsGid(gid_t gid) {
  int64_t refusal = gid == kNoId ? 0 : AnyRefusal("setfsgid");
  return static_cast<int>(Answered(KernelSetFsGid(g_io.thread, gid, refusal)));
}

// Never refused: the kernel has no way to, but for an argument.
int LibcGetGroups(int size, gid_t *absl_nullable list) {
  return static_cast<int>(Answered(KernelGetGroups(g_io.thread, size, list)));
}

mode_t LibcUmask(mode_t mask) { return KernelSetUmask(g_io.thread, mask); }

// A security module may refuse it, though none of the proof's kernels has one.
int LibcCapGet(cap_user_header_t absl_nonnull header,
               cap_user_data_t absl_nonnull data) {
  int64_t refusal = AnyRefusal("capget");
  if (refusal != 0) return static_cast<int>(Answered(refusal));
  return static_cast<int>(
      Answered(KernelCapGet(g_io.thread, *header,
                            SpanOf(data, _LINUX_CAPABILITY_U32S_3)
                                .first<_LINUX_CAPABILITY_U32S_3>())));
}

int LibcCapSet(cap_user_header_t absl_nonnull header,
               cap_user_data_t absl_nonnull data) {
  int64_t refusal = AnyRefusal("capset");
  return static_cast<int>(Answered(KernelCapSet(
      g_io.thread, *header,
      SpanOf(data, _LINUX_CAPABILITY_U32S_3).first<_LINUX_CAPABILITY_U32S_3>(),
      refusal)));
}

int64_t SyscallSetGroups(size_t count, const gid_t *absl_nonnull groups) {
  int64_t refusal = AnyRefusal("setgroups");
  return Answered(KernelSetGroups(g_io.thread, count, groups, refusal));
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
