// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The allocator of a program whose setup ran natively (snapshot_text.h): every
// malloc, free, realloc and calloc of the module is one of these. A block of
// the setup is a global of the proof's module, so its free only marks it; a use
// after that free is not found, a second free is. Memory of the proof's own run
// is malloc's, which crux watches as ever. None of them ever fails.
//
// Also the order of two addresses (module_text.h, step 5): crux has one between
// two in the same object only, and SQLite asks of null too, which is below all.
// And the copies of a length that is a value (step 6): of no bytes, none.
#include <cstddef>
#include <cstdint>
#include <iterator>

#include "absl/base/nullability.h"
#include "bedrock/proof/crucible.h"
#include "tools/sqlite_proof/proof_only/heap_block.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): called by names that the module's
// text gives them.
void *absl_nonnull Allocate(size_t size) __asm__("malloc");
void Release(void *absl_nonnull block) __asm__("free");
void *absl_nonnull Copy(void *absl_nonnull to, const void *absl_nullable from,
                        size_t size) __asm__("memcpy");
void *absl_nonnull Move(void *absl_nonnull to, const void *absl_nullable from,
                        size_t size) __asm__("memmove");
void *absl_nonnull Fill(void *absl_nonnull to, int byte,
                        size_t size) __asm__("memset");

bool AddressFrom(const void *absl_nullable a,
                 const void *absl_nullable b) __asm__("proof_address_from");
bool AddressFrom(const void *absl_nullable a, const void *absl_nullable b) {
  if (b == nullptr) return true;
  return a != nullptr && a >= b;
}

bool AddressAbove(const void *absl_nullable a,
                  const void *absl_nullable b) __asm__("proof_address_above");
bool AddressAbove(const void *absl_nullable a, const void *absl_nullable b) {
  if (a == nullptr) return false;
  return b == nullptr || a > b;
}

void CopySome(void *absl_nonnull to, const void *absl_nullable from,
              size_t size, bool is_volatile) __asm__("proof_memcpy");
void CopySome(void *absl_nonnull to, const void *absl_nullable from,
              size_t size, bool /*is_volatile*/) {
  if (size != 0) Copy(to, from, size);
}

void MoveSome(void *absl_nonnull to, const void *absl_nullable from,
              size_t size, bool is_volatile) __asm__("proof_memmove");
void MoveSome(void *absl_nonnull to, const void *absl_nullable from,
              size_t size, bool /*is_volatile*/) {
  if (size != 0) Move(to, from, size);
}

void *absl_nonnull HeapMalloc(size_t size) __asm__("proof_heap_malloc");
void *absl_nonnull HeapMalloc(size_t size) {
  auto *header =
      static_cast<BlockHeader *>(Allocate(size + sizeof(BlockHeader)));
  header->size = size;
  header->tag = BlockTag::kLive;
  return std::next(header);
}

void HeapFree(void *absl_nullable block) __asm__("proof_heap_free");
void HeapFree(void *absl_nullable block) {
  if (block == nullptr) return;
  BlockHeader *header = std::prev(static_cast<BlockHeader *>(block));
  bool ours = header->tag == BlockTag::kLive;
  CrucibleAssert(
      static_cast<uint8_t>(ours || header->tag == BlockTag::kOfSetup),
      "a-second-free", 0);
  header->tag = BlockTag::kFreed;
  if (ours) Release(header);
}

void *absl_nonnull HeapRealloc(void *absl_nullable block,
                               size_t size) __asm__("proof_heap_realloc");
void *absl_nonnull HeapRealloc(void *absl_nullable block, size_t size) {
  if (block == nullptr) return HeapMalloc(size);
  void *moved = HeapMalloc(size);
  size_t old = std::prev(static_cast<BlockHeader *>(block))->size;
  Copy(moved, block, old < size ? old : size);
  HeapFree(block);
  return moved;
}

void *absl_nonnull HeapCalloc(size_t count,
                              size_t size) __asm__("proof_heap_calloc");
void *absl_nonnull HeapCalloc(size_t count, size_t size) {
  void *block = HeapMalloc(count * size);
  Fill(block, 0, count * size);
  return block;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
