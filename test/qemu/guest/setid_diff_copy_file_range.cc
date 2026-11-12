// SPDX-License-Identifier: MIT
#include "test/qemu/guest/setid_diff.h"

namespace dcfs::setid_diff {

OpKind SelectedOperation() { return OpKind::kCopyFileRange; }

}  // namespace dcfs::setid_diff
