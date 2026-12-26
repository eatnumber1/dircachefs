// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A use of <xfs/xfs_fs.h> that is to be refused: an inline function of more
// than ten lines.
#include "tools/licence_use/fixtures/refused_use.h"

#include "tools/licence_use/fixtures/xfs_fs_header.h"

namespace dcfs {

bool FixtureHasSecondParent() {
  struct xfs_getparents parents = {};
  struct xfs_getparents_rec first = {};
  return xfs_getparents_next_rec(&parents, &first) != nullptr;
}

}  // namespace dcfs
