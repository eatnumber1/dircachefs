// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs4_acl.h"

#include <endian.h>
#include <linux/nfs4.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// Whom an entry of the list is about.
enum class Who {
  kOwner,
  kOwningGroup,
  kEveryone,
  kUser,     // by its number
  kGroup,    // by its number
  kUnknown,  // a name, which may stand for anybody
};

struct Principal {
  Who who = Who::kUnknown;
  uint32_t id = 0;
  bool operator==(const Principal &) const = default;
};

// Of no user or group: the kernel refuses a whole POSIX ACL with an entry of it
// (fs/posix_acl.c:posix_acl_from_xattr, Linux v6.12 and v6.18).
// Read, not pinned: if it did not, the entry would be one of nobody's
constexpr uint32_t kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);

struct Entry {
  bool allows = false;
  uint32_t rights = 0;  // NFS4_ACE_READ_DATA and so on
  Principal principal;
};

constexpr unsigned kBitsPerByte = 8;

// Takes the next XDR word (big-endian) off `bytes`.
absl::StatusOr<uint32_t> TakeWord(std::span<const char> &bytes) {
  if (bytes.size() < sizeof(uint32_t)) {
    return ProducedErrnoToStatus(EIO, "an NFSv4 ACL that is cut off");
  }
  uint32_t word = 0;
  for (char byte : bytes.first(sizeof(uint32_t))) {
    word = word << kBitsPerByte | static_cast<uint8_t>(byte);
  }
  bytes = bytes.subspan(sizeof(uint32_t));
  return word;
}

// Appends `value`'s `size` lowest bytes, lowest first.
void AppendLittleEndian(std::string &to, uint32_t value, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    to.push_back(static_cast<char>(value >> (i * kBitsPerByte)));
  }
}

// `name` as the server gives it: numbers from a Linux one for a client that
// authenticates by them (sec=sys; fs/nfsd/nfs4idmap.c:encode_name_from_id,
// Linux v6.18), else user@domain.
// Pinned: NfsFactsTest.AnAclOfTheServersIsThePosixOneLessItsMasksBits
Principal PrincipalOf(std::string_view name, bool group) {
  if (name == "OWNER@") return {.who = Who::kOwner};
  if (name == "GROUP@") return {.who = Who::kOwningGroup};
  if (name == "EVERYONE@") return {.who = Who::kEveryone};
  uint32_t id = 0;
  if (!absl::c_all_of(name, absl::ascii_isdigit) ||
      !absl::SimpleAtoi(name, &id) || id == kNoId) {
    return {.who = Who::kUnknown};
  }
  return {.who = group ? Who::kGroup : Who::kUser, .id = id};
}

// The entries of `list` that decide about the object itself.
absl::StatusOr<std::vector<Entry>> EntriesOf(std::span<const char> list) {
  std::vector<Entry> entries;
  ASSIGN_OR_RETURN(uint32_t count, TakeWord(list));
  for (; count > 0; --count) {
    ASSIGN_OR_RETURN(uint32_t type, TakeWord(list));
    ASSIGN_OR_RETURN(uint32_t flags, TakeWord(list));
    ASSIGN_OR_RETURN(uint32_t rights, TakeWord(list));
    ASSIGN_OR_RETURN(uint32_t length, TakeWord(list));
    // The name is padded to a whole word.
    size_t padded = (size_t{length} + sizeof(uint32_t) - 1) / sizeof(uint32_t) *
                    sizeof(uint32_t);
    if (list.size() < padded) {
      return ProducedErrnoToStatus(EIO, "an NFSv4 ACL that is cut off");
    }
    std::string_view name(list.first(length).begin(), list.first(length).end());
    list = list.subspan(padded);
    bool allows = type == NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE;
    // The others are for the server's log.
    if (!allows && type != NFS4_ACE_ACCESS_DENIED_ACE_TYPE) continue;
    // For new children, not for this object.
    if ((flags & NFS4_ACE_INHERIT_ONLY_ACE) != 0) continue;
    entries.push_back({.allows = allows,
                       .rights = rights,
                       .principal = PrincipalOf(
                           name, (flags & NFS4_ACE_IDENTIFIER_GROUP) != 0)});
  }
  return entries;
}

// The rwx that `rights` give, each only if all of its rights are there.
mode_t PermissionsOf(uint32_t rights, bool directory) {
  uint32_t write = NFS4_ACE_WRITE_DATA | NFS4_ACE_APPEND_DATA;
  if (directory) write |= NFS4_ACE_DELETE_CHILD;
  mode_t permissions = 0;
  if ((rights & NFS4_ACE_READ_DATA) != 0) permissions |= ACL_READ;
  if ((rights & write) == write) permissions |= ACL_WRITE;
  if ((rights & NFS4_ACE_EXECUTE) != 0) permissions |= ACL_EXECUTE;
  return permissions;
}

// Whether an entry about `of` may be about somebody whom the kernel takes for
// `asking`: groups overlap, and it asks the owner first, then the users, then
// the groups.
bool MayInclude(const Principal &of, Who asking) {
  if (of.who == Who::kUnknown) return true;
  if (of.who == Who::kOwningGroup || of.who == Who::kGroup) {
    return asking != Who::kEveryone;
  }
  return of.who == Who::kUser && asking == Who::kOwner;
}

// What `entries` give `asking`, for certain: the first entry about a right
// decides it (RFC 7530, 6.2.1), and one that may be about them only if it
// denies.
mode_t PermissionsFor(const Principal &asking, std::span<const Entry> entries,
                      bool directory) {
  uint32_t allowed = 0;
  uint32_t decided = 0;
  for (const Entry &entry : entries) {
    bool certain =
        entry.principal == asking || entry.principal.who == Who::kEveryone;
    if (!certain &&
        (entry.allows || !MayInclude(entry.principal, asking.who))) {
      continue;
    }
    if (entry.allows) allowed |= entry.rights & ~decided;
    decided |= entry.rights;
  }
  return PermissionsOf(allowed, directory);
}

// A POSIX ACL's entries, by tag and id, in the order that the kernel wants.
using PosixEntries = absl::btree_map<std::pair<uint32_t, uint32_t>, mode_t>;

constexpr mode_t kPermissions = ACL_READ | ACL_WRITE | ACL_EXECUTE;
constexpr unsigned kOwnerShift = 6;
constexpr unsigned kGroupShift = 3;

std::string WritePosix(const PosixEntries &entries) {
  std::string posix;
  AppendLittleEndian(posix, POSIX_ACL_XATTR_VERSION, sizeof(uint32_t));
  for (const auto &[key, permissions] : entries) {
    AppendLittleEndian(posix, key.first, sizeof(uint16_t));
    AppendLittleEndian(posix, permissions, sizeof(uint16_t));
    AppendLittleEndian(posix, key.second, sizeof(uint32_t));
  }
  return posix;
}

}  // namespace

absl::StatusOr<std::string> PosixAclOf(std::span<const char> nfs4,
                                       bool is_directory) {
  ASSIGN_OR_RETURN(std::vector<Entry> entries, EntriesOf(nfs4));
  auto permissions = [&](const Principal &asking) {
    return PermissionsFor(asking, entries, is_directory);
  };
  mode_t group = permissions({.who = Who::kOwningGroup});
  PosixEntries posix;
  // The mask lets each entry through.
  mode_t mask = group;
  for (const Entry &entry : entries) {
    if (entry.principal.who != Who::kUser &&
        entry.principal.who != Who::kGroup) {
      continue;
    }
    mode_t named = permissions(entry.principal);
    posix[{entry.principal.who == Who::kUser ? ACL_USER : ACL_GROUP,
           entry.principal.id}] = named;
    mask |= named;
  }
  posix[{ACL_USER_OBJ, kNoId}] = permissions({.who = Who::kOwner});
  posix[{ACL_GROUP_OBJ, kNoId}] = group;
  posix[{ACL_MASK, kNoId}] = mask;
  posix[{ACL_OTHER, kNoId}] = permissions({.who = Who::kEveryone});
  return WritePosix(posix);
}

bool ModeSaysAll(std::string_view posix, mode_t mode) {
  mode_t of_owner = mode >> kOwnerShift & kPermissions;
  mode_t of_group = mode >> kGroupShift & kPermissions;
  mode_t of_others = mode & kPermissions;
  std::span<const char> left(posix);
  if (left.empty()) return true;
  left = left.subspan(sizeof(struct posix_acl_xattr_header));
  for (; !left.empty();
       left = left.subspan(sizeof(struct posix_acl_xattr_entry))) {
    auto entry = Load<struct posix_acl_xattr_entry>(left);
    mode_t given = le16toh(entry.e_perm);
    switch (le16toh(entry.e_tag)) {
      case ACL_USER_OBJ:
        if ((of_owner & ~given) != 0) return false;
        break;
      case ACL_GROUP_OBJ:
        if (given != of_group) return false;
        break;
      case ACL_OTHER:
        if (given != of_others) return false;
        break;
      case ACL_MASK:
        break;
      default:
        return false;
    }
  }
  return true;
}

bool ModeIsOfAcl(std::string_view posix, mode_t mode) {
  std::span<const char> left(posix);
  if (left.empty()) return false;
  left = left.subspan(sizeof(struct posix_acl_xattr_header));
  mode_t of_acl = 0;
  for (; !left.empty();
       left = left.subspan(sizeof(struct posix_acl_xattr_entry))) {
    auto entry = Load<struct posix_acl_xattr_entry>(left);
    mode_t given = le16toh(entry.e_perm);
    switch (le16toh(entry.e_tag)) {
      case ACL_USER_OBJ:
        of_acl |= given << kOwnerShift;
        break;
      case ACL_MASK:
        of_acl |= given << kGroupShift;
        break;
      case ACL_OTHER:
        of_acl |= given;
        break;
      default:
        break;
    }
  }
  return of_acl == (mode & (S_IRWXU | S_IRWXG | S_IRWXO));
}

bool KernelSearchesAsServer(uid_t owner, gid_t group, mode_t mode,
                            std::string_view posix) {
  bool owner_searches = true;
  bool group_searches = true;
  bool others_search = true;  // each one named too
  std::span<const char> left(posix);
  if (!left.empty()) {
    left = left.subspan(sizeof(struct posix_acl_xattr_header));
  }
  for (; !left.empty();
       left = left.subspan(sizeof(struct posix_acl_xattr_entry))) {
    auto entry = Load<struct posix_acl_xattr_entry>(left);
    if ((le16toh(entry.e_perm) & ACL_EXECUTE) != 0) continue;
    switch (le16toh(entry.e_tag)) {
      case ACL_USER_OBJ:
        owner_searches = false;
        break;
      case ACL_GROUP_OBJ:
        group_searches = false;
        break;
      case ACL_MASK:  // it lets each entry through (PosixAclOf)
        break;
      default:
        others_search = false;
    }
  }
  constexpr mode_t kAllSearch = S_IXUSR | S_IXGRP | S_IXOTH;
  // Then it does not matter who is who.
  if (owner_searches && group_searches && others_search &&
      (mode & kAllSearch) == kAllSearch) {
    return true;
  }
  if (IsUnmappedId(owner) || IsUnmappedId(group)) return false;
  if ((mode & S_IXUSR) != 0 && !owner_searches) return false;
  bool by_mode_alone = (mode & S_IRWXG) == 0;
  return !by_mode_alone || (mode & S_IXOTH) == 0 || others_search;
}

bool IsUnmappedId(uint32_t id) {
  constexpr uint32_t kNobody = 65534;
  constexpr uint32_t kMinusTwo = 0xfffffffe;
  return id == kNobody || id == kMinusTwo;
}

bool ServerSurelyLetsRead(uid_t uid, uid_t owner, mode_t mode,
                          std::string_view posix) {
  if (uid == 0) return true;
  if (!ModeSaysAll(posix, mode)) return false;
  bool all_others_read = (mode & S_IRGRP) != 0 && (mode & S_IROTH) != 0;
  // Then `uid` may be the owner or not.
  if (IsUnmappedId(owner)) return all_others_read && (mode & S_IRUSR) != 0;
  return uid == owner ? (mode & S_IRUSR) != 0 : all_others_read;
}

}  // namespace dcfs
