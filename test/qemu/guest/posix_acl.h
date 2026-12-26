// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_POSIX_ACL_H_
#define TEST_QEMU_GUEST_POSIX_ACL_H_

// A POSIX ACL as its xattrs hold it, for the guest tests that set or serve one.

#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace dcfs {

// An entry: `perm` for `tag`, and for `id` where the tag has one.
struct PosixEntry {
  uint16_t tag = ACL_OTHER;
  uint16_t perm = 0;
  uint32_t id = static_cast<uint32_t>(ACL_UNDEFINED_ID);
};

inline void PutLittleEndian(std::vector<uint8_t> &out, uint32_t value,
                            size_t width) {
  constexpr int kByteBits = 8;
  constexpr uint32_t kLowByte = 0xff;
  for (size_t i = 0; i < width; ++i) {
    out.push_back(static_cast<uint8_t>(value & kLowByte));
    value >>= kByteBits;
  }
}

// system.posix_acl_access's value of `entries` (acl(5)'s order).
inline std::vector<uint8_t> PosixAcl(
    std::initializer_list<PosixEntry> entries) {
  std::vector<uint8_t> acl;
  PutLittleEndian(acl, POSIX_ACL_XATTR_VERSION, sizeof(uint32_t));
  for (const PosixEntry &entry : entries) {
    PutLittleEndian(acl, entry.tag, sizeof(uint16_t));
    PutLittleEndian(acl, entry.perm, sizeof(uint16_t));
    PutLittleEndian(acl, entry.id, sizeof(uint32_t));
  }
  return acl;
}

// One that lets the user `id` too read and search what its owner and group may,
// and nobody else: the mode it goes with is 0750.
inline std::vector<uint8_t> SearchedBy(uint32_t id) {
  constexpr uint16_t kAll = ACL_READ | ACL_WRITE | ACL_EXECUTE;
  constexpr uint16_t kSearch = ACL_READ | ACL_EXECUTE;
  return PosixAcl({{.tag = ACL_USER_OBJ, .perm = kAll},
                   {.tag = ACL_USER, .perm = kSearch, .id = id},
                   {.tag = ACL_GROUP_OBJ, .perm = kSearch},
                   {.tag = ACL_MASK, .perm = kSearch},
                   {.tag = ACL_OTHER, .perm = 0}});
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_POSIX_ACL_H_
