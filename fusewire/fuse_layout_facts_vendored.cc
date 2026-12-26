// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The facts of the header dcfs compiles against (//third_party/linux_uapi).
#include <span>

#include "fusewire/fuse_layout_facts.h"
#include "fusewire/fuse_layout_facts.inc"
#include "fusewire/fuse_layout_facts_7_45.inc"

namespace dcfs {

std::span<const Fact> VendoredFacts() { return kFacts; }
std::span<const Fact> VendoredLateFacts() { return kLateFacts; }

}  // namespace dcfs
