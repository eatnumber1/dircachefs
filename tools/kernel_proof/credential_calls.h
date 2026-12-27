// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's calls that read and change a thread's
// credentials, for proofs about programs that make them: each does to a
// CredentialThread what the kernel's call does to the thread, and answers as
// the kernel answers its caller, an errno as a negative number.
//
// harness_credential_calls.cc proves, over the kernel's own code, that whatever
// the kernel answers and leaves is what the stand-in answers and leaves, or,
// where the kernel had no memory, what it does with a `refusal`. These files
// are linked into that proof with GPL code, so they include nothing else of the
// repository and nothing of Abseil (Apache-2.0, which the GPL's second version
// does not go with; LLVM's library has an exception for it): so clang's
// own _Nonnull and _Nullable say here what absl_nonnull says elsewhere.
//
// What each call requires (Require) of its caller:
// - setgroups sets one group;
// - capget and capset are of the calling thread, in the third version of
//   their header, and capset gives no inheritable capability;
// - umask is given permission bits alone. (The kernel drops others, but
//   crux-llvm 0.12 dies of that in a proof that joins its paths.)
//
// What they assume of the thread, and do not check:
// - it is root's, with real, effective and saved ids 0, in the first user
//   namespace, with the default securebits, a full bounding set, and no
//   inheritable or ambient capability;
// - it has one supplementary group, no id of it is -1, and its sets hold only
//   capabilities that there are.
// The kernel's calls keep all of this so, which is proved too.

#ifndef DCFS_TOOLS_KERNEL_PROOF_CREDENTIAL_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_CREDENTIAL_CALLS_H_

#include <linux/capability.h>

#include <cstddef>
#include <cstdint>
#include <span>

namespace dcfs {

struct CredentialThread {
  uint32_t fsuid;
  uint32_t fsgid;
  uint32_t group;
  uint32_t umask;
  uint64_t effective;
  uint64_t permitted;
};

// What a call asks of its caller. The program that links the stand-ins defines
// it: a proof of the caller proves it, and the proof against the kernel, which
// is about callers that keep to it, assumes it.
void Require(bool condition, const void *_Nonnull what);

// `refusal` is 0, or the answer (an errno as a negative number) with which the
// kernel refuses a call that it could have done: it had no memory, or a
// security module said no.
int64_t KernelSetFsUid(CredentialThread &thread, uint32_t uid, int64_t refusal);
int64_t KernelSetFsGid(CredentialThread &thread, uint32_t gid, int64_t refusal);
int64_t KernelSetGroups(CredentialThread &thread, size_t count,
                        const uint32_t *_Nonnull groups, int64_t refusal);
int64_t KernelGetGroups(const CredentialThread &thread, int size,
                        uint32_t *_Nullable groups);
// Never refused, so the answer is the mask before and no errno.
uint32_t KernelSetUmask(CredentialThread &thread, uint32_t mask);
// The two words of a capability set, the low one first.
using CapabilityWords =
    std::span<__user_cap_data_struct, _LINUX_CAPABILITY_U32S_3>;
using ConstCapabilityWords =
    std::span<const __user_cap_data_struct, _LINUX_CAPABILITY_U32S_3>;
int64_t KernelCapGet(const CredentialThread &thread,
                     const __user_cap_header_struct &header,
                     CapabilityWords data);
int64_t KernelCapSet(CredentialThread &thread,
                     const __user_cap_header_struct &header,
                     ConstCapabilityWords data, int64_t refusal);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_CREDENTIAL_CALLS_H_
