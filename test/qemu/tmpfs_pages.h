// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pages the kernel's initramfs unpacking takes of the root file system
// (README.md, "Guest image margin").
#ifndef TEST_QEMU_TMPFS_PAGES_H_
#define TEST_QEMU_TMPFS_PAGES_H_

#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs::guest_margin {

inline constexpr uint64_t kPageBytes = 4096;

// The blocks of the root tmpfs that unpacking `cpio` (newc archives one after
// the other, as init/initramfs.c reads them) takes: a page for each page of a
// regular file's data, rounded up (do_copy writes every byte of it, shmem
// takes a block for each page written), and one for a symbolic link whose
// target and its NUL do not fit in 128 bytes (mm/shmem.c, shmem_symlink
// and SHORT_SYMLINK_LEN; shorter ones live in the inode). Directories, devices
// and empty files take none. An error for bytes that are not a newc header
// where one must be.
absl::StatusOr<uint64_t> TmpfsPages(std::string_view cpio);

}  // namespace dcfs::guest_margin

#endif  // TEST_QEMU_TMPFS_PAGES_H_
