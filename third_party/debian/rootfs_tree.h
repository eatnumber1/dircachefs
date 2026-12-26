// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of an image before it is made. They are in memory until
// WriteTo, so a path is resolved through the links of the image alone and no
// entry can reach a file of the host.
#ifndef DCFS_THIRD_PARTY_DEBIAN_ROOTFS_TREE_H_
#define DCFS_THIRD_PARTY_DEBIAN_ROOTFS_TREE_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {

// What a path of the image is.
struct RootfsNode {
  // kFile, kDirectory or kSymlink; the paths of a hard link share a node.
  TarKind kind = TarKind::kFile;
  mode_t mode = 0;  // with the bits of the type
  uid_t uid = 0;
  gid_t gid = 0;
  int64_t mtime = 0;
  int64_t size = 0;  // of a file
  // The contents of a file, or if `source` is not empty those of the host's
  // file there.
  std::string contents;
  std::string source;
  std::string target;
};

class RootfsTree {
 public:
  // `epoch` is the time of a directory that no entry names.
  explicit RootfsTree(int64_t epoch);

  // Adds an entry as tar extracts it: over what is at its path, unless that is
  // a directory, and through the links in the path to it, for which a
  // directory that is missing is made. A directory where a link to one is, is
  // that one.
  absl::Status Add(const TarEntry &entry);

  // Adds the host's file at `source`, in the same way, root's and with the time
  // `epoch`. It is read when the tree is written.
  absl::Status AddHostFile(std::string_view name, std::string_view source,
                           mode_t mode);

  // Each path but the root's, without a slash before it, and its node. The
  // paths ascend, so a directory comes before what is in it.
  const absl::btree_map<std::string, size_t> &paths() const { return paths_; }
  const RootfsNode &NodeAt(size_t index) const { return nodes_[index]; }
  const RootfsNode &root() const { return nodes_[0]; }

  // Writes the tree into the directory `root`, which is empty, with the times
  // of the nodes. The owner and the modes are the caller's.
  absl::Status WriteTo(std::string_view root) const;

 private:
  // The path of the directory `path` with every link in it followed; one that
  // is missing is made.
  absl::StatusOr<std::string> ResolveDirectory(std::string_view path);
  // The path of `name`, whose last component is not followed.
  absl::StatusOr<std::string> Place(std::string_view name);
  // As Place, for what is no directory: an error where one is.
  absl::StatusOr<std::string> PlaceOfFile(std::string_view name);
  // Puts what is no directory at `name`.
  absl::Status PutNode(std::string_view name, RootfsNode node);

  int64_t epoch_;
  std::vector<RootfsNode> nodes_;
  // The node of each path; the root's is 0 and has no path here.
  absl::btree_map<std::string, size_t> paths_;
};

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_ROOTFS_TREE_H_
