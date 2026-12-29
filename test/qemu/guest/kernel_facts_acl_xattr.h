// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Entry point for the single-target tmpfs ACL xattr listing test.
#ifndef TEST_QEMU_GUEST_KERNEL_FACTS_ACL_XATTR_H_
#define TEST_QEMU_GUEST_KERNEL_FACTS_ACL_XATTR_H_

namespace dcfs {

// Mounts a tmpfs under TestTmp() and checks POSIX access ACL xattr listing.
void RunAclXattrOnTmpfs();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_FACTS_ACL_XATTR_H_
