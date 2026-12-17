// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <span>

#include "test/qemu/guest/setid_diff.h"

namespace dcfs {

SetidOpKind SetidSelectedOperation() { return SetidOpKind::kCopyFileRange; }

std::span<const SetidDivergence> SetidOperationDivergences() { return {}; }

}  // namespace dcfs
