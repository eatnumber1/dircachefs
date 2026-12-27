// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The root file systems of the guests that need more than the busybox
// initramfs: xfstests' and SQLite's. guest/init mounts one, changes its root to
// it and runs the test there. Every file is root's, and a file that any
// program of the host may run is one that every user of the guest may run.
#ifndef TEST_QEMU_GUEST_ROOTFS_H_
#define TEST_QEMU_GUEST_ROOTFS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "third_party/debian/rootfs_tree.h"

namespace dcfs {

// Paths of the host.
struct XfstestsInputs {
  // A static busybox: a link to it stands for each applet that no Debian
  // package has a program for.
  std::string busybox;
  // A directory with the Debian packages unpacked (debian_tree), which has no
  // merged-usr links. Bazel's sandbox makes each file in it an absolute link
  // to the file, and each link one to the link (measured 2026-12-21, F2002).
  std::string debian;
  // The files of the repository @xfstests, and the programs built of it.
  std::vector<std::string> xfstests;
  std::vector<std::string> helpers;
  // For /xfstests/dcfs, by their last component.
  std::vector<std::string> lists;
  // For /usr/local/bin, which is before /bin in PATH, by name.
  absl::btree_map<std::string, std::string> wrappers;
};
absl::StatusOr<RootfsTree> XfstestsTree(const XfstestsInputs &inputs,
                                        int64_t epoch);

struct SqliteInputs {
  std::string busybox;
  std::string testfixture;
  std::vector<std::string> tcl_library;  // files of @tcl//:library
  std::vector<std::string> tests;        // files of @sqlite_src//:test_files
};
absl::StatusOr<RootfsTree> SqliteTree(const SqliteInputs &inputs,
                                      int64_t epoch);

// The size of an image that holds `tree` and leaves `margin` bytes for what the
// guest writes, a whole number of MiB. A margin too small shows only in the
// guest, where guest/init says so.
int64_t ImageBytes(const RootfsTree &tree, int64_t margin);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ROOTFS_H_
