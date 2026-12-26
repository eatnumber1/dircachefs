// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The facts of the include/uapi/linux/fuse.h of the 6.12 kernel
// (//third_party/linux_uapi:fuse_h_6_12).
// Read, not pinned: fuse_layout_test compares the headers of the kernels.
#include <span>

#include "fusewire/fuse_layout_facts.h"
#include "fusewire/fuse_layout_facts.inc"

namespace dcfs {

std::span<const Fact> Kernel6_12Facts() { return kFacts; }
std::span<const Fact> Kernel6_12LateFacts() { return {}; }

}  // namespace dcfs
