// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The switch to the caller and back (dcfs/as_caller.cc:RunAsCaller) and the
// wrappers of the calls that it makes (bedrock/syscalls.cc), as they are, for
// crux-llvm, over stand-ins for the kernel's calls (credential_stubs.cc) that
// //tools/kernel_proof proves against the kernel's own code.
//
// Proved, for every uid, gid, group, umask, capability set, `required` set and
// RootCapabilities, a caller shown to lack CAP_FOWNER, CAP_SYS_RESOURCE, both
// or none, and every call that the kernel refuses:
// - the body runs once with exactly the caller's credentials and capabilities,
//   or not at all, and an error is returned, which is so only if a call was
//   refused or the caller has an id that is none;
// - after a return the thread has root's ids and its own group, umask and
//   capabilities again, so after a refused step back there is none;
// - the process ends only if the call before was refused.
//
// Not covered: more than one supplementary group on either side; an inheritable
// capability; a daemon that starts with other capabilities than exactly those
// of <linux/capability.h>, with other securebits than the default, without a
// full bounding set, or in another user namespace than the first (the stand-ins
// assume all of these); what is logged before the process ends; that the
// templates of as_caller.h give the body's answer on (as_caller_test).

#include <linux/capability.h>
#include <sys/types.h>

#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "dcfs/as_caller.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

constexpr uint32_t kNoId = UINT32_MAX;

// The effective set of a call as `caller` (dcfs/as_caller.h: RootCapabilities).
CapabilitySet Expected(const Credentials &caller, CapabilitySet required,
                       RootCapabilities root) {
  CapabilitySet all = kEveryCapability;
  if (caller.uid != 0 || root == RootCapabilities::kItsOwn) {
    CapabilitySet own = CapabilitySet::FromKernel(
        caller.capabilities.ToKernel() | required.ToKernel());
    own.Add(CAP_SETFCAP);
    return own;
  }
  if (root == RootCapabilities::kTheDaemonsButCapFsetid) {
    all.Remove(CAP_FSETID);
  }
  if (root == RootCapabilities::kTheDaemonsButItsOwnSysResource &&
      !caller.capabilities.Has(CAP_SYS_RESOURCE)) {
    all.Remove(CAP_SYS_RESOURCE);
  }
  if (caller.lacks_cap_fowner) all.Remove(CAP_FOWNER);
  if (caller.lacks_cap_sys_resource) all.Remove(CAP_SYS_RESOURCE);
  return all;
}

RootCapabilities AnyRoot() {
  uint32_t root = Any32("root");
  Assume(root <=
         static_cast<uint32_t>(RootCapabilities::kTheDaemonsButCapFsetid));
  return static_cast<RootCapabilities>(root);
}

// Any of permission bits, as the kernel sends and keeps it.
mode_t AnyUmask(const void *absl_nonnull name) {
  constexpr mode_t kPermissions = 0777;
  mode_t umask = Any32(name);
  Assume(umask <= kPermissions);
  return umask;
}

void Prove() {
  constexpr uint64_t kAll = kEveryCapability.ToKernel();
  gid_t group = Any32("daemons-group");
  mode_t umask = AnyUmask("daemons-umask");
  Assume(group != kNoId);
  g_io.thread = {.fsuid = 0,
                 .fsgid = 0,
                 .group = group,
                 .umask = umask,
                 .effective = kAll,
                 .permitted = kAll};

  gid_t callers_group = Any32("group");
  Credentials caller = {
      .uid = Any32("uid"),
      .gid = Any32("gid"),
      .groups = {callers_group},
      .umask = AnyUmask("umask"),
      .lacks_cap_fowner = Either("lacks-cap-fowner"),
      .lacks_cap_sys_resource = Either("lacks-cap-sys-resource"),
      .capabilities = CapabilitySet::FromKernel(Any64("capabilities"))};
  CapabilitySet required = CapabilitySet::FromKernel(Any64("required"));
  RootCapabilities root = AnyRoot();

  absl::Status answer = RunAsCaller(caller, required, root, [&] {
    ++g_io.bodies;
    Check(g_io.thread.fsuid == caller.uid, "body-uid");
    Check(g_io.thread.fsgid == caller.gid, "body-gid");
    Check(g_io.thread.group == callers_group, "body-group");
    Check(g_io.thread.umask == caller.umask, "body-umask");
    Check(g_io.thread.effective ==
              (Expected(caller, required, root).ToKernel() & kAll),
          "body-capabilities");
    Check(g_io.thread.permitted == kAll, "body-permitted");
  });

  // No thread has the id -1, and dcfs may answer so without a call.
  bool valid =
      caller.uid != kNoId && caller.gid != kNoId && callers_group != kNoId;
  Check(!answer.ok() || valid, "answer-of-no-id");
  Check(answer.ok() || !valid || g_io.refused, "error-without-a-refusal");
  Check(g_io.bodies == (answer.ok() ? 1 : 0), "bodies");
  Check(g_io.thread.fsuid == 0 && g_io.thread.fsgid == 0, "after-ids");
  Check(g_io.thread.group == group, "after-group");
  Check(g_io.thread.umask == umask, "after-umask");
  Check(g_io.thread.effective == kAll && g_io.thread.permitted == kAll,
        "after-capabilities");
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
