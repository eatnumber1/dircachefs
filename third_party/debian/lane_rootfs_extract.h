// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_
#define DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::lane_rootfs {

// What the extractor changes about how it writes a tree: a change bumps it, so
// the new tree gets a new directory. Design:
// docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, section 1.
inline constexpr int kFormatVersion = 1;

struct Options {
  // The tar, and the file holding its sha256 (hex, optionally followed by
  // whitespace and a name, as sha256sum writes it).
  std::string tar_path;
  std::string sha256_path;
  // The directory that holds the trees: `<cache_root>/<sha256>-v<N>`.
  std::string cache_root;
  int format_version = kFormatVersion;
};

// Ensures `<cache_root>/<sha256>-v<N>` holds the tar, read-only, and returns
// its path. If it exists the tar is not read. Otherwise the tar is read and
// its hash checked against the file's, ReadTar and LinkProblems must accept
// it, and it is unpacked into `<key>.tmp.<pid>` (a pure unpacker: nothing the
// tar does not hold is added), made read-only and renamed to `<key>`. Nothing
// is written outside the directory: members are placed through directory
// descriptors, one component at a time, following the tar's own symlinks as
// TarTree::Resolve does. A member that cannot be placed (a device node, a
// socket) fails the extraction.
absl::StatusOr<std::string> Ensure(const Options &options);

// Removes the tree at `path` if there is one, making each directory writable
// first (an extracted tree is read-only) and not following a symlink. Best
// effort: a failure here never hides the error that led to it.
void RemoveTree(const std::string &path);

// A name in a directory and whether the filesystem says it is a directory.
struct DirectoryEntry {
  std::string name;
  bool directory;
};

// The entries of the open directory `dir` except "." and "..", sorted by name
// (so what is built from them does not depend on the order the filesystem
// lists them in).
absl::StatusOr<std::vector<DirectoryEntry>> ListDirectory(
    const FileDescriptor &dir);

}  // namespace dcfs::lane_rootfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_
