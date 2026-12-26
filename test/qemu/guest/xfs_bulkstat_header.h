// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// <xfs/xfs_fs.h> of xfsprogs (xfslibs-dev's header, @xfsprogs//:xfs_fs_header)
// for the bulkstat ioctls, with the things xfsprogs' own <xfs/xfs.h> and
// <xfs/linux.h> give it first and this test does not include them for (they
// need <uuid/uuid.h>): the empty __user (the target's copts define it, as
// xfs.h does), the project id type
// (xfs_types.h: typedef uint32_t prid_t) and the offset type (linux.h:
// typedef off_t xfs_off_t).
#ifndef TEST_QEMU_GUEST_XFS_BULKSTAT_HEADER_H_
#define TEST_QEMU_GUEST_XFS_BULKSTAT_HEADER_H_

#include <linux/types.h>
#include <sys/types.h>

#include <cstdint>

// NOLINTBEGIN(readability-identifier-naming): xfsprogs' own type names.
using prid_t = uint32_t;
using xfs_off_t = off_t;
// NOLINTEND(readability-identifier-naming)

#include <xfs/xfs_fs.h>  // IWYU pragma: export

#endif  // TEST_QEMU_GUEST_XFS_BULKSTAT_HEADER_H_
