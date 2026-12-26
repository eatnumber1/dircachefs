// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An access ACL of a chosen length, for the tests of what a long one does.
#ifndef TEST_QEMU_GUEST_ACL_NAMING_H_
#define TEST_QEMU_GUEST_ACL_NAMING_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dcfs {

// An access ACL of `entries` entries in its xattr form (at least 5): the owner
// may read and write, so may each user it names (`named`, and uids nobody has),
// and nobody else anything.
std::vector<uint8_t> AclNaming(uid_t named, size_t entries);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ACL_NAMING_H_
