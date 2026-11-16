// SPDX-License-Identifier: MIT
#include "test/qemu/guest/setid_diff.h"

namespace dcfs::setid_diff {

OpKind SelectedOperation() { return OpKind::kChown; }

}  // namespace dcfs::setid_diff
