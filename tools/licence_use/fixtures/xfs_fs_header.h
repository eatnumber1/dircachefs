// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// <xfs/xfs_fs.h> after the names it needs. The headers it gets them from
// in <xfs/xfs.h> are not used: one of them is under the GPL.
#ifndef DCFS_TOOLS_LICENCE_USE_FIXTURES_XFS_FS_HEADER_H_
#define DCFS_TOOLS_LICENCE_USE_FIXTURES_XFS_FS_HEADER_H_

#include <linux/types.h>
#include <sys/ioctl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>

// NOLINTBEGIN(readability-identifier-naming): the names the header uses.
using prid_t = uint32_t;
using xfs_off_t = off_t;
// NOLINTEND(readability-identifier-naming)

#include <xfs/xfs_fs.h>  // IWYU pragma: export

#endif  // DCFS_TOOLS_LICENCE_USE_FIXTURES_XFS_FS_HEADER_H_
