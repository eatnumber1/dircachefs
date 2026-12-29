// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Runs `proof_prefix` of the module it is linked with (NativeHalf of
// snapshot_text.h) and writes the memory that leaves, for ProofHalf to read:
//   G NAME SIZE      a global that can change
//   H NAME SIZE      a block of the heap (heap.cc's, header and all)
// and after each, for every eight bytes of it (or the few last):
//   p NAME OFFSET HEX  what may be the address of a byte of what NAME is
//   r HEX              any other
// The argument is the byte that fills new memory: what stays of it was never
// written. The kernel puts each run elsewhere, so that what is left of an
// address of something gone differs too. NativeMalloc says what it adds.

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "tools/sqlite_proof/proof_only/heap_block.h"

namespace dcfs {

// A row of @proof_table.
// NOLINTNEXTLINE(misc-use-internal-linkage): the type of a name of the module.
struct ModuleRow {
  uint8_t *absl_nonnull at;
  int64_t size;
  const void *absl_nonnull name;  // a C string
  enum class Kind : int64_t { kConstant, kVariable, kFunction } kind;
};

namespace {

constexpr size_t kWord = 8;

// A block, in front of its bytes.
struct alignas(std::max_align_t) Block {
  Block *absl_nullable next;
  size_t size;
};

constinit Block *absl_nullable g_blocks = nullptr;  // the newest first
constinit bool g_written = false;                   // no more to register
constinit uint8_t g_fill = 0;
constinit bool g_failed = false;

std::span<uint8_t> BytesOf(Block &block) {
  void *bytes = std::next(&block);
  return SpanOf(static_cast<uint8_t *>(bytes), block.size);
}

std::string_view NameOf(const ModuleRow &row) {
  return static_cast<const char *>(row.name);
}

// What an address may be one of. One past the end is of it too.
struct Place {
  uintptr_t at;
  size_t size;
  std::string name;
};

// The setup goes on, and may well crash: the run is red either way.
void Fail(std::string_view what) {
  absl::FPrintF(stderr, "%s\n", what);
  g_failed = true;
}

// The place that has `address`, if one does. Of two, where one ends and the
// next starts, the next; of two that start at one address, the first here.
const Place *absl_nullable Find(std::span<const Place> places,
                                uintptr_t address) {
  auto after = std::ranges::upper_bound(places, address, {}, &Place::at);
  if (after == places.begin()) return nullptr;
  uintptr_t start = std::prev(after)->at;
  const Place &place = *std::ranges::lower_bound(places, start, {}, &Place::at);
  return address - start <= place.size ? &place : nullptr;
}

void Write(std::string_view kind, std::string_view name,
           std::span<const uint8_t> bytes, std::span<const Place> places) {
  absl::PrintF("%s %s %d\n", kind, name, bytes.size());
  for (size_t at = 0; at < bytes.size(); at += kWord) {
    std::array<uint8_t, kWord> raw = {};
    std::span<const uint8_t> now =
        bytes.subspan(at, std::min(kWord, bytes.size() - at));
    std::ranges::copy(now, raw.begin());
    auto word = std::bit_cast<uint64_t>(raw);
    const Place *place = now.size() == kWord ? Find(places, word) : nullptr;
    if (place == nullptr) {
      absl::PrintF("r %x\n", word);
    } else {
      absl::PrintF("p %s %d %x\n", place->name, word - place->at, word);
    }
  }
}

void Dump(std::span<const ModuleRow> table) {
  std::vector<Block *> blocks;
  for (Block *block = g_blocks; block != nullptr; block = block->next) {
    blocks.push_back(block);
  }
  std::ranges::reverse(blocks);
  std::vector<Place> places;
  for (const ModuleRow &row : table) {
    places.push_back({.at = std::bit_cast<uintptr_t>(row.at),
                      .size = row.kind == ModuleRow::Kind::kFunction
                                  ? 0
                                  : static_cast<size_t>(row.size),
                      .name = std::string(NameOf(row))});
  }
  auto name = [](size_t i) { return absl::StrCat("@proof_block_", i); };
  for (size_t i = 0; i < blocks.size(); ++i) {
    void *bytes = BytesOf(*blocks[i]).data();
    auto *header = static_cast<BlockHeader *>(bytes);
    if (header->tag == BlockTag::kLive) header->tag = BlockTag::kOfSetup;
    places.push_back({.at = std::bit_cast<uintptr_t>(header),
                      .size = blocks[i]->size,
                      .name = name(i)});
  }
  std::ranges::stable_sort(places, {}, &Place::at);
  for (const ModuleRow &row : table) {
    if (row.kind != ModuleRow::Kind::kVariable) continue;
    Write("G", NameOf(row), SpanOf(row.at, static_cast<size_t>(row.size)),
          places);
  }
  for (size_t i = 0; i < blocks.size(); ++i) {
    Write("H", name(i), BytesOf(*blocks[i]), places);
  }
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): names of the module, and of crux.
extern const ModuleRow kTable __asm__("proof_table");
extern const int64_t kTableSize __asm__("proof_table_size");
void ProofPrefix() __asm__("proof_prefix");

void *absl_nonnull NativeMalloc(size_t size) __asm__("proof_native_malloc");
void *absl_nonnull NativeMalloc(size_t size) {
  // A short string over the first bytes of an address of something gone leaves
  // a word that may be an address in every run. If the block it seems to be of
  // starts at the same distance from a multiple of 256 (or, for a string of two
  // bytes, of 65536) in each, it is at one offset too, and ProofHalf takes the
  // string for an address. The kernel moves a run by whole pages, so without
  // more that is so by chance. Here each fill has a distance of its own. What
  // is
  // left of an address of a global is not helped: that still has the chance.
  constexpr size_t kApart = 256;
  size_t distance = alignof(Block) * (g_fill % (kApart / alignof(Block)));
  size_t whole = distance + sizeof(Block) + size;
  void *memory =
      std::aligned_alloc(kApart, (whole + kApart - 1) / kApart * kApart);
  void *moved = std::next(static_cast<uint8_t *>(memory),
                          static_cast<ptrdiff_t>(distance));
  auto *block = static_cast<Block *>(moved);
  *block = {.next = g_blocks, .size = size};
  if (!g_written) g_blocks = block;
  std::ranges::fill(BytesOf(*block), g_fill);
  return BytesOf(*block).data();
}

// Nothing is given back, so an address is one block's for ever.
void NativeFree(void *absl_nonnull memory) __asm__("proof_native_free");
void NativeFree(void *absl_nonnull memory) {
  Block *freed = std::prev(static_cast<Block *>(memory));
  Block **link = &g_blocks;
  while (*link != nullptr && *link != freed) link = &(*link)->next;
  if (*link != nullptr) *link = freed->next;
}

}  // namespace dcfs

namespace bedrock {

void CrucibleAssume(uint8_t condition, const void *absl_nonnull /*file*/,
                    int /*line*/) {
  if (condition == 0) dcfs::Fail("the setup assumes what is not so");
}

void CrucibleAssert(uint8_t condition, const void *absl_nonnull what,
                    int /*line*/) {
  if (condition == 0) dcfs::Fail(static_cast<const char *>(what));
}

void CrucibleHavocMemory(void *absl_nonnull /*memory*/, size_t /*length*/) {
  dcfs::Fail("the setup asks for any value");
}

int8_t CrucibleInt8(const void *absl_nonnull /*name*/) {
  dcfs::Fail("the setup asks for any value");
  return 0;
}

int64_t CrucibleInt64(const void *absl_nonnull /*name*/) {
  dcfs::Fail("the setup asks for any value");
  return 0;
}

}  // namespace bedrock

namespace dcfs {
// NOLINTEND(misc-use-internal-linkage)

namespace {

void Run() {
  ProofPrefix();
  g_written = true;
  Dump(SpanOf(&kTable, static_cast<size_t>(kTableSize)));
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  int fill = 0;
  if (args.size() != 2 || !absl::SimpleAtoi(args[1], &fill)) {
    dcfs::Fail("usage: native_half FILL (0 to 255)");
    return 1;
  }
  dcfs::g_fill = static_cast<uint8_t>(fill);
  dcfs::Run();
  return dcfs::g_failed || std::fflush(stdout) != 0 ? 1 : 0;
}
