// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <span>

#include "test/qemu/guest/setid_diff.h"

namespace dcfs::setid_diff {

OpKind SelectedOperation() { return OpKind::kCopyFileRange; }

std::span<const Divergence> OperationDivergences() { return {}; }

}  // namespace dcfs::setid_diff
