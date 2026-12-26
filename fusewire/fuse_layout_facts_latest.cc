// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The facts of the include/uapi/linux/fuse.h of the latest kernel
// (//third_party/linux_uapi:fuse_h_latest).
// Read, not pinned: fuse_layout_test compares the headers of the kernels.
#include <span>

#include "fusewire/fuse_layout_facts.h"
#include "fusewire/fuse_layout_facts.inc"
#include "fusewire/fuse_layout_facts_7_45.inc"

namespace dcfs {

std::span<const Fact> KernelLatestFacts() { return kFacts; }
std::span<const Fact> KernelLatestLateFacts() { return kLateFacts; }

}  // namespace dcfs
