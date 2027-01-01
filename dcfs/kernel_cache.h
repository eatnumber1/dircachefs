// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lent by fusewire: step 7 deletes this file. Build nothing new on it.
#ifndef DCFS_KERNEL_CACHE_H_
#define DCFS_KERNEL_CACHE_H_

// The kernel's FUSE caches, for the changes dcfs makes that the kernel does
// not follow by itself. A file attribute set (FS_IOC_SETFLAGS,
// FS_IOC_FSSETXATTR) changes the inode's ctime, and on xfs may clear setuid
// and setgid, yet neither fs/fuse/ioctl.c:fuse_fileattr_set nor
// fs/file_attr.c:vfs_fileattr_set drops the FUSE inode's cached attributes
// (Linux v7.3-rc7), so a stat(2) right after would show the ones from before
// (docs/design.md, "copy_file_range, reflinks, ioctls and O_TMPFILE"). The
// others are formal/kcache.tla's (DirCacheFS::DropKernelAttrs): a writable
// open, after which a mapping's stores change the file with no request;
// every change through dcfs, whose inodes the kernel marks without moving
// their attr_version, so that a GETATTR answered before it would be
// installed after it; and an error reply after a backing change.
// Pinned: FuseInvalInodeFactsTest.AFileAttributeSetKeepsTheAttributes
//
// Production: SessionLoop (dcfs/session_loop.h), which owns the session
// libfuse's notifications go through. Tests: a fake.

#include <cstdint>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"

namespace dcfs {

class KernelCache {
 public:
  KernelCache() = default;
  KernelCache(const KernelCache &) = delete;
  KernelCache &operator=(const KernelCache &) = delete;
  KernelCache(KernelCache &&) = delete;
  KernelCache &operator=(KernelCache &&) = delete;
  virtual ~KernelCache();

  // Drops the kernel's cached attributes of the FUSE inode `ino`, so that
  // its next stat(2) asks dcfs. Safe to call while serving a request on
  // `ino` itself: dropping attributes alone takes no inode lock (see
  // SessionLoop::DropAttributes).
  virtual absl::Status DropAttributes(uint64_t ino) = 0;
};

// Drops nothing: what a Context starts with, before the session exists.
// Stateless.
inline KernelCache &NoKernelCache() {
  class None final : public KernelCache {
   public:
    absl::Status DropAttributes(uint64_t /*ino*/) override {
      return absl::OkStatus();
    }
  };
  static absl::NoDestructor<None> none;
  return *none;
}

}  // namespace dcfs

#endif  // DCFS_KERNEL_CACHE_H_
