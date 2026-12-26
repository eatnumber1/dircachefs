// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The switch to the caller and back (dcfs/as_caller.cc:RunAsCaller, as it is),
// for crux-llvm, over the stubs of its system calls (io_stubs.cc).
//
// Proved, for every uid, gid, group, umask, capability set, `required` set and
// RootCapabilities, a caller shown to lack CAP_FOWNER, CAP_SYS_RESOURCE, both
// or none, and every answer
// of each call:
// - the body runs once with exactly the caller's credentials and capabilities,
//   or, a step having been refused, not at all, and an error is returned;
// - after a return the thread has root's ids and its own group, umask and
//   capabilities again;
// - after a refused step back there is no return.
//
// Not covered: more than one supplementary group on either side; an inheritable
// capability; a daemon that starts with other capabilities than exactly those
// of <linux/capability.h>; the kernel, whose rules are io_stubs.cc's; what is
// logged before the process ends; that the templates of as_caller.h give the
// body's answer on (as_caller_test).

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
  g_io.group = group;
  g_io.umask = umask;
  g_io.effective = g_io.permitted = kAll;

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
    g_io.back = true;
    Check(!g_io.refused, "body-after-a-refused-step");
    Check(g_io.fsuid == caller.uid, "body-uid");
    Check(g_io.fsgid == caller.gid, "body-gid");
    Check(g_io.group == callers_group, "body-group");
    Check(g_io.umask == caller.umask, "body-umask");
    Check(
        g_io.effective == (Expected(caller, required, root).ToKernel() & kAll),
        "body-capabilities");
    Check(g_io.permitted == kAll, "body-permitted");
  });

  Check(!g_io.ending, "return-after-a-refused-step-back");
  Check(answer.ok() == !g_io.refused, "answer");
  Check(g_io.bodies == (answer.ok() ? 1 : 0), "bodies");
  Check(g_io.fsuid == 0 && g_io.fsgid == 0, "after-ids");
  Check(g_io.group == group, "after-group");
  Check(g_io.umask == umask, "after-umask");
  Check(g_io.effective == kAll && g_io.permitted == kAll, "after-capabilities");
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
