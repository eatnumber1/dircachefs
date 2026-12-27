// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for the credential calls (credential_calls.cc) against the
// kernel's own code of them (kernel_glue.c), for crux-llvm.
//
// Proved, for each of the seven calls, for every state of the thread within
// the bounds of credential_calls.h, every argument, and every way for the
// kernel's allocations to fail:
// - where none failed, the kernel answers and leaves the thread, and writes to
//   the caller's memory, just what the stand-in does without a refusal;
// - where one failed, that, or what the stand-in does refused;
// - the thread keeps to those bounds, and nothing else of its credentials
//   changes but what is named below.
//
// Not covered:
// - a security module (none is built in; the stand-in's refusals may be any
//   errno, so a module that only refuses is within them);
// - another configuration than LKL's for one CPU: not that of the guests or of
//   a distribution, where, with CONFIG_SECURITY, the same rules are reached
//   through the security hooks. The CredentialsFactsTest cases run on those;
// - what the stand-in does not show: the keyrings, and that a change of a
//   filesystem id clears the parent-death signal and may change whether the
//   process is dumpable (kernel/cred.c:commit_creds);
// - memory of the caller that is not there (EFAULT); other threads; that the
//   kernel frees what it allocates.

#include <linux/capability.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "tools/kernel_proof/credential_calls.h"
#include "tools/kernel_proof/kernel_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int32_t crucible_int32_t(const void *_Nonnull name);
int64_t crucible_int64_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

constexpr uint32_t kNoId = UINT32_MAX;
constexpr uint32_t kPermissions = 0777;
constexpr uint64_t kEveryCapability = (uint64_t{1} << (CAP_LAST_CAP + 1)) - 1;

enum class Call : uint32_t {
  kSetFsUid,
  kSetFsGid,
  kSetGroups,
  kGetGroups,
  kSetUmask,
  kCapGet,
  kCapSet,
};

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
uint32_t Any32(const void *_Nonnull name) {
  return static_cast<uint32_t>(crucible_int32_t(name));
}
uint64_t Any64(const void *_Nonnull name) {
  return static_cast<uint64_t>(crucible_int64_t(name));
}

// Any thread within the bounds. No id of a thread is -1, and it has no
// capability that is none: the kernel lets none in, which is proved below.
CredentialThread AnyThread() {
  CredentialThread thread = {.fsuid = Any32("fsuid"),
                             .fsgid = Any32("fsgid"),
                             .group = Any32("group"),
                             .umask = Any32("umask"),
                             .effective = Any64("effective"),
                             .permitted = Any64("permitted")};
  Assume(thread.fsuid != kNoId && thread.fsgid != kNoId &&
         thread.group != kNoId);
  Assume(thread.umask <= kPermissions);
  Assume((thread.effective & ~kEveryCapability) == 0 &&
         (thread.permitted & ~kEveryCapability) == 0);
  return thread;
}

// The arguments of a call, and the caller's memory that it reads or writes.
struct Arguments {
  uint32_t id;
  int32_t size;
  uint32_t group;
  __user_cap_header_struct header;
  std::array<__user_cap_data_struct, _LINUX_CAPABILITY_U32S_3> data;
};

Arguments AnyArguments() {
  Arguments any = {.id = Any32("id"),
                   .size = static_cast<int32_t>(Any32("size")),
                   .group = Any32("argument-group"),
                   .header = {.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0},
                   .data = {}};
  for (__user_cap_data_struct &word : any.data) {
    word = {.effective = Any32("argument-effective"),
            .permitted = Any32("argument-permitted"),
            .inheritable = Any32("argument-inheritable")};
  }
  return any;
}

int64_t OfTheKernel(Call call, Arguments &with) {
  switch (call) {
    case Call::kSetFsUid:
      return kernel_proof_setfsuid(with.id);
    case Call::kSetFsGid:
      return kernel_proof_setfsgid(with.id);
    case Call::kSetGroups:
      return kernel_proof_setgroups(1, &with.group);
    case Call::kGetGroups:
      return kernel_proof_getgroups(with.size, &with.group);
    case Call::kSetUmask:
      return kernel_proof_umask(with.id);
    case Call::kCapGet:
      return kernel_proof_capget(&with.header, with.data.data());
    case Call::kCapSet:
      return kernel_proof_capset(&with.header, with.data.data());
  }
  __builtin_unreachable();
}

int64_t OfTheStandIn(Call call, CredentialThread &thread, Arguments &with,
                     int64_t refusal) {
  switch (call) {
    case Call::kSetFsUid:
      return KernelSetFsUid(thread, with.id, refusal);
    case Call::kSetFsGid:
      return KernelSetFsGid(thread, with.id, refusal);
    case Call::kSetGroups:
      return KernelSetGroups(thread, 1, &with.group, refusal);
    case Call::kGetGroups:
      return KernelGetGroups(thread, with.size, &with.group);
    case Call::kSetUmask:
      return KernelSetUmask(thread, with.id);
    case Call::kCapGet:
      return KernelCapGet(thread, with.header, with.data);
    case Call::kCapSet:
      return KernelCapSet(thread, with.header, with.data, refusal);
  }
  __builtin_unreachable();
}

bool Same(const __user_cap_data_struct &a, const __user_cap_data_struct &b) {
  return a.effective == b.effective && a.permitted == b.permitted &&
         a.inheritable == b.inheritable;
}

bool Same(const Arguments &a, const Arguments &b) {
  return a.id == b.id && a.size == b.size && a.group == b.group &&
         a.header.version == b.header.version && a.header.pid == b.header.pid &&
         Same(a.data.front(), b.data.front()) &&
         Same(a.data.back(), b.data.back());
}

bool Same(const KernelProofThread &kernel, const CredentialThread &thread) {
  return kernel.fsuid == thread.fsuid && kernel.fsgid == thread.fsgid &&
         kernel.group == thread.group && kernel.umask == thread.umask &&
         kernel.effective == thread.effective &&
         kernel.permitted == thread.permitted;
}

// One call of the stand-in from the same start, compared with the kernel's.
bool StandInDoes(Call call, CredentialThread thread, Arguments with,
                 int64_t refusal, int64_t answer,
                 const KernelProofThread &after, const Arguments &left) {
  int64_t of_the_stand_in = OfTheStandIn(call, thread, with, refusal);
  return answer == of_the_stand_in && Same(after, thread) && Same(left, with);
}

void Prove(Call call) {
  CredentialThread thread = AnyThread();
  Arguments with = AnyArguments();
  KernelProofThread before = {.fsuid = thread.fsuid,
                              .fsgid = thread.fsgid,
                              .group_count = 1,
                              .group = thread.group,
                              .umask = thread.umask,
                              .effective = thread.effective,
                              .permitted = thread.permitted,
                              .rest_unchanged = 1};
  kernel_proof_begin(&before);

  Arguments left = with;
  int64_t answer = OfTheKernel(call, left);
  KernelProofThread after = {};
  kernel_proof_read(&after);

  bool as_done = StandInDoes(call, thread, with, 0, answer, after, left);
  if (kernel_proof_refused() == 0) {
    Check(as_done, "as-the-stand-in");
  } else {
    Check(as_done ||
              StandInDoes(call, thread, with, -ENOMEM, answer, after, left),
          "as-the-stand-in-refused");
  }
  Check(after.group_count == 1, "one-group-after");
  Check(after.rest_unchanged != 0, "the-rest-unchanged");
  Check(after.fsuid != kNoId && after.fsgid != kNoId && after.group != kNoId,
        "ids-after");
  Check(after.umask <= kPermissions, "umask-after");
  Check((after.effective & ~kEveryCapability) == 0 &&
            (after.permitted & ~kEveryCapability) == 0,
        "capabilities-after");
#ifdef VACUITY
  // A run that finds each of these reaches each call's end.
  bool changed = !Same(after, thread) || !Same(left, with);
  if (kernel_proof_refused() != 0) Check(false, "vacuity-refused");
  if (call == Call::kSetFsUid && changed) Check(false, "vacuity-setfsuid");
  if (call == Call::kSetFsGid && changed) Check(false, "vacuity-setfsgid");
  if (call == Call::kSetGroups && changed) Check(false, "vacuity-setgroups");
  if (call == Call::kGetGroups && changed) Check(false, "vacuity-getgroups");
  if (call == Call::kSetUmask && changed) Check(false, "vacuity-umask");
  if (call == Call::kCapGet && changed) Check(false, "vacuity-capget");
  if (call == Call::kCapSet && changed) Check(false, "vacuity-capset");
#endif
}

void ProveAnyCall() {
  uint32_t call = Any32("call");
  Assume(call <= static_cast<uint32_t>(Call::kCapSet));
  Prove(static_cast<Call>(call));
}

}  // namespace

void Require(bool condition, const void *_Nonnull /*what*/) {
  Assume(condition);
}

}  // namespace dcfs

int main() {
  dcfs::ProveAnyCall();
  return 0;
}
