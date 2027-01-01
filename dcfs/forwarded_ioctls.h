// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FORWARDED_IOCTLS_H_
#define DCFS_FORWARDED_IOCTLS_H_

// The ioctls that dcfs hands to the backing filesystem, for the handler and for
// the test that has a case for each.

#include <linux/fs.h>

#include "bedrock/ioctl_requests.h"  // kFsIocShutdown

namespace dcfs {

// What a forwarded ioctl is to the object it is sent on, and to dcfs.
enum class IoctlEffect {
  // Reads the object (its flags, its generation): forwarded as root.
  kReadsObject,
  // Changes the object's flags and its ctime: a mutation of its attributes,
  // made as the caller.
  kChangesObject,
  // Addresses the backing filesystem, not the object (FITRIM discards its
  // free space; the label is its superblock's): no object changes and
  // nothing dcfs records does (formal/README.md, "What is modelled, and
  // what is not"), so no mutation, no refresh and no drop. Made as the
  // caller, so that the backing filesystem's own check of CAP_SYS_ADMIN
  // decides as natively.
  kAddressesFilesystem,
  // F1442: stops the backing filesystem (FS_IOC_SHUTDOWN), as
  // kAddressesFilesystem goes, with the flag the caller's memory holds at
  // the request's pointer. Nothing dcfs records changes: what the stop
  // costs the backing filesystem is what a crash at that instant costs it,
  // which the dirty set already covers, and the sync points that follow
  // fail (formal/dcfs_steps.tla's BackingStop, StopSafe).
  kStopsFilesystem,
};

// One ioctl that DirCacheFS::Ioctl forwards. Its argument is a plain buffer,
// framed by the kernel from its _IOC direction and size (fs/fuse/ioctl.c:
// fuse_do_ioctl; Linux v6.12 and v7.3-rc7), which leaves FS_IOC_SHUTDOWN's flag
// out (StopBacking reads it). `same_in_compat`: the layout is the same for a
// 32-bit caller (three __u64, a char array, a u32), so its ioctl is forwarded
// as it is. The framing is pinned for FS_IOC_SHUTDOWN alone; the sizes that
// FITRIM's and the labels' buffers get are read, not pinned.
// Pinned: FuseShutdownFactsTest.TheServerGetsOnlyThePointerAndReadsTheFlagThere
struct ForwardedIoctl {
  unsigned int cmd;
  IoctlEffect effect;
  bool same_in_compat;
};

// All of them (FITRIM, the label and FS_IOC_SHUTDOWN: russ, 2026-12-11, "Behave
// like the backing"; docs/design.md, "Ioctls" and "Discard and the label"). A
// new one needs a case in trim_label_test's
// EachIoctlWritesTheBytesThatTheBackingWrites, which fails without.
inline constexpr ForwardedIoctl kForwardedIoctls[] = {
    {.cmd = FS_IOC_GETFLAGS,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_SETFLAGS,
     .effect = IoctlEffect::kChangesObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_FSGETXATTR,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_FSSETXATTR,
     .effect = IoctlEffect::kChangesObject,
     .same_in_compat = false},
    {.cmd = FS_IOC_GETVERSION,
     .effect = IoctlEffect::kReadsObject,
     .same_in_compat = false},
    {.cmd = FITRIM,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = FS_IOC_GETFSLABEL,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = FS_IOC_SETFSLABEL,
     .effect = IoctlEffect::kAddressesFilesystem,
     .same_in_compat = true},
    {.cmd = static_cast<unsigned int>(kFsIocShutdown),
     .effect = IoctlEffect::kStopsFilesystem,
     .same_in_compat = true},
};

}  // namespace dcfs

#endif  // DCFS_FORWARDED_IOCTLS_H_
