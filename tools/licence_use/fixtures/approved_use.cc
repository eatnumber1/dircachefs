// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Uses of <xfs/xfs_fs.h> that section 5 of LGPL 2.1 leaves unrestricted: two
// structures and an ioctl's number, as dcfs uses them, and an inline function
// of six lines.
#include "tools/licence_use/fixtures/approved_use.h"

#include <cstdint>

#include "tools/licence_use/fixtures/xfs_fs_header.h"

namespace dcfs {

uint32_t FixtureGeneration() {
  struct xfs_bstat answer = {};
  return answer.bs_gen;
}

uint64_t FixtureRequest() {
  struct xfs_fsop_bulkreq request = {};
  request.icount = 1;
  return XFS_IOC_FSBULKSTAT_SINGLE + static_cast<uint64_t>(request.icount);
}

uint32_t FixtureProject() {
  struct xfs_bstat stat = {};
  return bstat_get_projid(&stat);
}

}  // namespace dcfs
