// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_CREDENTIALS_H_
#define BEDROCK_CREDENTIALS_H_

#include <linux/capability.h>
#include <sys/types.h>

#include <cstdint>
#include <vector>

#include "bedrock/capability_set.h"

namespace bedrock {

// The capabilities the kernel takes out of a thread's effective set when its
// fsuid leaves 0, and puts back from the permitted set when it returns:
// include/linux/capability.h:CAP_FS_SET, used by
// security/commoncap.c:cap_task_fix_setuid (Linux v7.3-rc7).
// Pinned: CredentialsFactsTest.AnFsuidMovesTheFilesystemCapabilitiesAlone
inline constexpr CapabilitySet kFilesystemCapabilities =
    CapabilitySet::FromKernel(
        (uint64_t{1} << CAP_CHOWN) | (uint64_t{1} << CAP_MKNOD) |
        (uint64_t{1} << CAP_DAC_OVERRIDE) |
        (uint64_t{1} << CAP_DAC_READ_SEARCH) | (uint64_t{1} << CAP_FOWNER) |
        (uint64_t{1} << CAP_FSETID) | (uint64_t{1} << CAP_MAC_OVERRIDE) |
        (uint64_t{1} << CAP_LINUX_IMMUTABLE));

// Every capability this kernel's headers name: what a caller other than root
// may hold, and what a backing call made as it (as_caller.h's AsCaller) carries
// exactly as the caller holds it.
inline constexpr CapabilitySet kEveryCapability =
    CapabilitySet::FromKernel((uint64_t{1} << (CAP_LAST_CAP + 1)) - 1);

// The filesystem identity of whoever a backing operation is performed for:
// a FUSE request's caller (FuseRequest::Caller), as the kernel reported it
// (fuse_req_ctx) plus the caller's supplementary groups (read from
// /proc/<pid>/task/<pid>/status: see FuseRequest::Caller). The backing
// layer switches the thread's filesystem credentials to this around the
// syscalls whose outcome depends on who asks (see as_caller.h's AsCaller).
struct Credentials {
  uid_t uid;
  gid_t gid;
  std::vector<gid_t> groups;
  // The caller's umask (fuse_ctx::umask), which the kernel sends with
  // CREATE, MKDIR and MKNOD instead of applying it itself (dcfs requests
  // FUSE_CAP_DONT_MASK); 0 for every other request, where no object is
  // created. AsCaller makes it the process umask around the backing
  // syscall, so that the backing filesystem applies it, or does not where
  // the parent directory has a default ACL, exactly as for a local create.
  mode_t umask = 0;
  // Whether `groups` may not be the caller's: /proc names no thread for it, or
  // one with other credentials (nfsd's, acting for its client). A chmod with
  // setgid then runs with CAP_FSETID (SetAttrFd): the kernel has judged the bit
  // by the caller's true groups, and the backing filesystem could not. Read,
  // not pinned: were nfsd's thread to show its client's uid with its own
  // groups, an NFS client's `chmod g+s` would lose the bit.
  bool groups_unknown = false;
  // Whether the caller holds CAP_FSETID in its own user namespace, which
  // maps the owner and group of the inode a SETATTR changes: the kernel's
  // capable_wrt_inode_uidgid (kernel/capability.c:490-497 (Linux v7.3-rc7)),
  // which keeps setgid for it on a write, where the FUSE flag and dcfs's init
  // namespace check see no CAP_FSETID. Only the privilege removal of a
  // SETATTR consults it (SuidgidClearedByWrite); false everywhere else.
  // Pinned: SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
  bool cap_fsetid_over_inode = false;
  // Whether the caller holds CAP_FSETID over the inode a SETATTR chowns or a
  // SETXATTR gives an access ACL, in the init user namespace or in its own
  // one that maps the inode's owner and group: the kernel's whole
  // capable_wrt_inode_uidgid, by which a native chown keeps setgid on a file
  // without group execute outside the caller's groups, and a native ACL set
  // keeps it outside them (fs/attr.c:setattr_should_drop_sgid,
  // fs/posix_acl.c:posix_acl_update_mode (Linux v7.3-rc7)). Only those two
  // consult it (as_caller.h's AsCallerWithCapFsetidOf); false everywhere else.
  // Pinned: SetidFactsTest.AChownOfNothingAtBobsFsuidWithCapFsetidKeepsSetgid
  // Pinned: SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
  bool cap_fsetid_wrt_inode = false;
  // Whether a root caller is shown to lack CAP_FOWNER over the inode a SETATTR
  // chowns (FuseRequest::CallerIsShownWithout): its backing calls then lack it
  // too, though they keep the daemon's other capabilities. A chown that clears
  // setuid or setgid needs it of anyone but the owner, and the kernel's FUSE
  // side asks nobody. False everywhere else.
  // Pinned: FuseSetattrFactsTest.AChownThatClearsSetuidIsNotAskedOfTheCaller
  bool lacks_cap_fowner = false;
  // Whether a root caller is shown to lack CAP_SYS_RESOURCE, by which a quota's
  // hard limit does not hold its caller: its backing calls then lack it too,
  // though they keep the daemon's other capabilities. False where /proc cannot
  // tell (FuseRequest::Caller): a machine's own root that dcfs cannot see, from
  // its pid namespace, would otherwise be held by limits that natively do not
  // hold it. What is left wrong then is a write that natively fails.
  bool lacks_cap_sys_resource = false;
  // The capabilities a caller other than root holds in dcfs's user
  // namespace, its whole effective set as its /proc status shows it
  // (FuseRequest::Caller). AsCaller makes the backing call with these and no
  // others of the daemon's (backing.cc): it raises again the filesystem ones
  // (kFilesystemCapabilities) that a switch to the caller's nonzero fsuid
  // takes out of the thread's effective set, and takes out the rest that the
  // caller lacks (CAP_SYS_RESOURCE: ext4's blocks reserved for root, quota
  // hard limits), so that the backing call decides as the native one would.
  // Empty for root, whose own calls keep every capability but those that it is
  // shown to lack (above), and where /proc cannot vouch for them.
  CapabilitySet capabilities;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_CREDENTIALS_H_
