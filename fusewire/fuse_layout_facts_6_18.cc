// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The facts of the include/uapi/linux/fuse.h of the 6.18 kernel
// (//third_party/linux_uapi:fuse_h_6_18).
// Read, not pinned: fuse_layout_test compares the headers of the kernels.
#include <span>

#include "fusewire/fuse_layout_facts.h"
#include "fusewire/fuse_layout_facts.inc"
#include "fusewire/fuse_layout_facts_7_45.inc"

namespace dcfs {

std::span<const Fact> Kernel6_18Facts() { return kFacts; }
std::span<const Fact> Kernel6_18LateFacts() { return kLateFacts; }

}  // namespace dcfs
