// SPDX-License-Identifier: MIT
#include "test/qemu/guest/setid_diff.h"

namespace dcfs::setid_diff {

OpKind SelectedOperation() { return OpKind::kFallocate; }

}  // namespace dcfs::setid_diff
