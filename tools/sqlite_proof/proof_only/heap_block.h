// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_PROOF_ONLY_HEAP_BLOCK_H_
#define TOOLS_SQLITE_PROOF_PROOF_ONLY_HEAP_BLOCK_H_

#include <cstddef>
#include <cstdint>

namespace dcfs {

// Which kind of block one is, and that it is one.
enum class BlockTag : uint64_t {
  kLive = 0x11,
  kFreed = 0x22,
  // Of the setup (native_half.cc): in the proof it is a global, which its
  // free cannot give back.
  kOfSetup = 0x33,
};

// What heap.cc puts before each block.
struct alignas(std::max_align_t) BlockHeader {
  uint64_t size;
  BlockTag tag;
};

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_HEAP_BLOCK_H_
