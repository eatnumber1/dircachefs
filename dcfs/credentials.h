// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_CREDENTIALS_H_
#define DCFS_CREDENTIALS_H_

#include <sys/types.h>

#include <vector>

namespace dcfs {

// The filesystem identity of whoever a backing operation is performed for:
// a FUSE request's caller (FuseRequest::Caller), as the kernel reported it
// (fuse_req_ctx) plus the caller's supplementary groups (read from
// /proc/<pid>/task/<pid>/status: see FuseRequest::Caller). The backing
// layer switches the thread's filesystem credentials to this around the
// syscalls whose outcome depends on who asks (see backing.cc's AsCaller).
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
  // Whether the caller holds CAP_FSETID in its own user namespace, which
  // maps the owner and group of the inode a SETATTR changes: the kernel's
  // capable_wrt_inode_uidgid (kernel/capability.c:490-497 (Linux v7.3-rc7)),
  // which keeps setgid for it on a write, where the FUSE flag and dcfs's init
  // namespace check see no CAP_FSETID. Only the privilege removal of a
  // SETATTR consults it (SuidgidClearedByWrite); false everywhere else.
  bool cap_fsetid_over_inode = false;
  // Whether the caller holds CAP_FSETID over the inode a SETATTR chowns, in
  // the init user namespace or in its own one that maps the inode's owner and
  // group: the kernel's whole capable_wrt_inode_uidgid, by which a native
  // chown keeps setgid on a file without group execute outside the caller's
  // groups (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)).
  // Only the chown consults it (backing.cc's AsCallerWithCapFsetidOf); false
  // everywhere else.
  bool cap_fsetid_for_chown = false;
};

}  // namespace dcfs

#endif  // DCFS_CREDENTIALS_H_
