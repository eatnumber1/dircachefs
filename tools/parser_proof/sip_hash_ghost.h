// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What SipHash was given, for the proof of what a hidden name is of.
#ifndef TOOLS_PARSER_PROOF_SIP_HASH_GHOST_H_
#define TOOLS_PARSER_PROOF_SIP_HASH_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "dcfs/sip_hash.h"

namespace dcfs {

struct Hashed {
  static constexpr size_t kMost = 64;  // chosen: room for the proof's files
  int calls;
  SipHashKey key;
  std::array<uint8_t, kMost> bytes;
  size_t size;
};

// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern Hashed g_hashed __asm__("proof_hashed");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SIP_HASH_GHOST_H_
