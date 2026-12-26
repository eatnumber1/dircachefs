// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes the disk images of the test guests from tar files, without privilege
// (README.md, "Image assembly"). An image is reproducible: its times are the
// packages' own or the epoch given, which e2fsprogs takes for its clock
// (SOURCE_DATE_EPOCH clamps to it every time that is later).
#ifndef DCFS_THIRD_PARTY_DEBIAN_MKROOTFS_H_
#define DCFS_THIRD_PARTY_DEBIAN_MKROOTFS_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "third_party/debian/rootfs_tree.h"

namespace dcfs {

// Files of the host to add at `destination`, root's: each path without
// `prefix`, or if that is empty its last component.
struct HostFiles {
  std::string destination;
  std::string prefix;
  std::vector<std::string> paths;
};

struct ImageContents {
  std::string tar;
  std::vector<HostFiles> files;
  // Later than the time of each package's file: one that is not is an error,
  // since it would be clamped.
  int64_t epoch = 0;
};

// An ext4 image of `size` bytes at `out`, with the ownership and the modes of
// the tree.
struct NewImage {
  std::string out;
  off_t size = 0;
  std::string mke2fs;
  std::string mke2fs_conf;
  std::string debugfs;
  std::string label = "dcfs-rootfs";
  std::string uuid = "6dcf5000-0000-4000-8000-000000000001";
  std::string hash_seed = "6dcf5000-0000-4000-8000-000000000002";
  bool journal = true;
};
// `epoch` is the clock.
absl::Status WriteImage(const RootfsTree &tree, int64_t epoch,
                        const NewImage &image);
// Of the contents and the paths that no package ships.
absl::Status MakeImage(const ImageContents &contents, const NewImage &image);

// The disk image `base`, a qcow2 whose first partition is ext4, with every file
// of the contents that it lacks, and lines added to its lists of users, at
// `out` as a compressed qcow2.
struct DerivedImage {
  std::string base;
  std::string out;
  std::string qemu_img;
  std::string debugfs;
  std::vector<std::string> passwd_lines;
  std::vector<std::string> group_lines;
};
absl::Status DeriveImage(const ImageContents &contents,
                         const DerivedImage &image);

// Bytes, above 0, from a number that may have the unit K, M or G (1024 each)
// after it.
absl::StatusOr<off_t> ParseSize(std::string_view text);

// Where the first partition of a GPT begins, in bytes, by the text of the disk
// at `path`.
absl::StatusOr<off_t> FirstPartition(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_MKROOTFS_H_
