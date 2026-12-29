// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts (U6, row F3263): tmpfs POSIX access ACL xattr listing, linked
// into the ext4 target alone so it runs once rather than once per disk type.
// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// tmpfs ACL implementation.
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_facts_acl_xattr.h"

namespace dcfs {
namespace {

TEST(AclXattrFactsTest, Tmpfs) { RunAclXattrOnTmpfs(); }

}  // namespace
}  // namespace dcfs
