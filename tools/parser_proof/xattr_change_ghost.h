// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that change an xattr (xattr_change_stubs.cc) keep
// for the harness: what was asked of dcfs, which the calls are checked against,
// and what they did. The object, and which call fails, are in xattr_ghost.h.
#ifndef TOOLS_PARSER_PROOF_XATTR_CHANGE_GHOST_H_
#define TOOLS_PARSER_PROOF_XATTR_CHANGE_GHOST_H_

#include <sys/types.h>

#include <array>
#include <cstddef>

#include "bedrock/fd.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

inline constexpr InodeId kXattrInode = 7;

// The descriptors on the object: the O_PATH one that dcfs opens by the inode or
// is given for a removed file, the one of an open file, and one opened anew.
using XattrFd = size_t;
inline constexpr XattrFd kPathFd = 0;
inline constexpr XattrFd kOpenFd = 1;
inline constexpr XattrFd kReopenedFd = 2;
inline constexpr size_t kXattrFds = 3;

struct XattrChange {
  // The request: a set of `value` or a remove, on a file of `type`.
  bool remove = false;
  ShortBytes name;
  ShortBytes value;
  int flags = 0;
  mode_t type = 0;
  // What the object has once it was changed: the backing decides, as an ACL is
  // stored in another form, or not at all.
  StoredXattr after;

  // How often the xattr was changed, by which descriptor, and which were opened
  // here and which closed.
  int changes = 0;
  XattrFd changed_by = kPathFd;
  std::array<bool, kXattrFds> opened = {};
  std::array<bool, kXattrFds> closed = {};
};
extern XattrChange g_xattr_change __asm__("proof_xattr_change");

FileDescriptor NumberedFd(XattrFd fd);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_CHANGE_GHOST_H_
