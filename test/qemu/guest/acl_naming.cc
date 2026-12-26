// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/acl_naming.h"

#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dcfs {

std::vector<uint8_t> AclNaming(uid_t named, size_t entries) {
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  constexpr size_t kNotNamed =
      5;  // the owner, `named`, the group, mask, others
  constexpr uint32_t kFirstUid = 100'000;  // chosen: past every user here
  posix_acl_xattr_header header = {.a_version = POSIX_ACL_XATTR_VERSION};
  std::vector<posix_acl_xattr_entry> list = {
      {.e_tag = ACL_USER_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
      {.e_tag = ACL_USER, .e_perm = kReadWrite, .e_id = named}};
  for (size_t i = 0; i < entries - kNotNamed; ++i) {
    list.push_back({.e_tag = ACL_USER,
                    .e_perm = kReadWrite,
                    .e_id = static_cast<uint32_t>(kFirstUid + i)});
  }
  list.push_back({.e_tag = ACL_GROUP_OBJ, .e_perm = 0, .e_id = kNoId});
  list.push_back({.e_tag = ACL_MASK, .e_perm = kReadWrite, .e_id = kNoId});
  list.push_back({.e_tag = ACL_OTHER, .e_perm = 0, .e_id = kNoId});
  auto start = std::bit_cast<std::array<uint8_t, sizeof(header)>>(header);
  std::vector<uint8_t> bytes(start.begin(), start.end());
  for (const posix_acl_xattr_entry &entry : list) {
    auto one = std::bit_cast<std::array<uint8_t, sizeof(entry)>>(entry);
    bytes.insert(bytes.end(), one.begin(), one.end());
  }
  return bytes;
}

}  // namespace dcfs
