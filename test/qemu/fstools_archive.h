// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The part of a guest's initramfs that formats the disks in its RAM
// (qemu_test's `ram_disks`): mke2fs, mkfs.xfs and mkfs.btrfs, glibc's loader,
// the libraries they need, and the mke2fs profile, all under /opt/fstools. The
// guest runs each program through that loader with --library-path
// (guest/ramdisk_lib.sh), so none of the guest's own libraries is needed.
#ifndef TEST_QEMU_FSTOOLS_ARCHIVE_H_
#define TEST_QEMU_FSTOOLS_ARCHIVE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The libraries that the dynamic section of `file` names (DT_NEEDED), none if
// it is no ELF64 file.
absl::StatusOr<std::vector<std::string>> NeededLibraries(std::string_view file);

// The newc archive, uncompressed. `tree` is a directory with the Debian
// packages unpacked, `mke2fs_conf` the path of the profile.
absl::StatusOr<std::string> FstoolsArchive(std::string_view tree,
                                           std::string_view mke2fs_conf);

}  // namespace dcfs

#endif  // TEST_QEMU_FSTOOLS_ARCHIVE_H_
