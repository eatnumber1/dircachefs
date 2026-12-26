// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/*
 * A stand-in for xfsprogs' <xfs/xfs.h>, written for this repository: xfsprogs'
 * own also includes <uuid/uuid.h>, which most of the programs have no other
 * use for. xfstests' ltp/fsstress.c names the XFS ioctl structures and calls
 * xfsctl() unconditionally, and ltp/fsx.c gets getopt_long from the real
 * header. The structures and numbers are the pinned xfsprogs' own, after the
 * names its headers need first. Every XFS-specific ioctl goes to the file
 * system under test through ioctl(2): dcfs answers none of them (FUSE has no
 * ioctl for it) and fsstress counts the failure, so the coverage lost is
 * exactly fsstress's XFS-only operations.
 */
#ifndef DCFS_XFSTESTS_SHIM_XFS_H
#define DCFS_XFSTESTS_SHIM_XFS_H

#include <getopt.h>
#include <linux/fs.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <time.h>

#ifndef __user
#define __user
#endif
typedef uint32_t prid_t;
typedef off_t xfs_off_t;

#include <xfs/xfs_fs.h>
#include <xfs/xfs_fs_compat.h>

static inline int xfsctl(const char *path, int fd, int cmd, void *arg) {
  (void)path;
  return ioctl(fd, (unsigned long)cmd, arg);
}

#endif
