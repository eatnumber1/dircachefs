// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_TAR_TREE_H_
#define DCFS_THIRD_PARTY_DEBIAN_TAR_TREE_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs::tar_tree {

// One member of a tar. `type` is the typeflag ('0' file, '1' hard link, '2'
// symlink, '5' directory, ...; a NUL typeflag is read as '0'); `link` is the
// link name of a hard link or symlink and empty for the others. `mode` (the
// permission bits of the header), `mtime` (seconds) and `data` (the member's
// bytes, a view into the tar ReadTar was given) are for an unpacker; the
// checks below do not use them.
struct TarEntry {
  std::string path;
  char type;
  std::string link;
  unsigned mode = 0;
  long long mtime = 0;
  std::string_view data;
};

// The members of the tar in `data`, in order. Reads ustar, GNU ('L' and 'K'
// long names) and pax (POSIX.1-2001: 'x' records path and linkpath) tars.
// Fails on a header with a bad checksum or number, on data cut short, on data
// after the first zero block, on a pax size or a global pax header (which the
// producer, bsdtar, does not write; reading past them could skip a link) and
// on a tar without its end-of-archive block, so a file that is not a tar is an
// error and not an empty listing.
absl::StatusOr<std::vector<TarEntry>> ReadTar(std::string_view data);

// How a path resolved: inside the tree, above its root or past 40 symlinks.
enum class Outcome { kOk, kEscape, kLoop };

struct Resolved {
  Outcome outcome;
  // The path from the root with every symlink followed (only for kOk).
  std::string path;
};

// The tree a tar describes, as the rootfs would be unpacked: the members, their
// ancestors as directories and the symlinks, which resolution follows
// inside the tree (an absolute target starts at the root).
class TarTree {
 public:
  explicit TarTree(std::span<const TarEntry> entries);

  // `path` (relative to the root; a leading '/' means the root) resolved
  // through the symlinks. The last component is followed only if
  // `follow_last`.
  Resolved Resolve(std::string_view path, bool follow_last) const;

  // Whether `path`, which Resolve returned, names a member or an ancestor.
  bool Contains(std::string_view path) const { return types_.contains(path); }

 private:
  absl::flat_hash_map<std::string, char> types_;
  absl::flat_hash_map<std::string, std::string> symlinks_;
};

// One line per symlink or hard link of `entries` that leaves the tree: a
// symlink with an empty target or that resolves above the root or loops, a
// hard link whose name is absolute, climbs above the root or is not a member
// (found through the symlinks of its path).
std::vector<std::string> LinkProblems(std::span<const TarEntry> entries);

// One line per path of `wanted` missing from `entries` once resolved through
// their symlinks; `a|b` is satisfied by either.
std::vector<std::string> MissingPaths(std::span<const TarEntry> entries,
                                      std::span<const std::string> wanted);

}  // namespace dcfs::tar_tree

#endif  // DCFS_THIRD_PARTY_DEBIAN_TAR_TREE_H_
