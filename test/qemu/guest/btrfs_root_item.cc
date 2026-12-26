// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/btrfs_root_item.h"

#include <fcntl.h>
#include <linux/btrfs_tree.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/crc/crc32c.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"

// The format, as Linux v6.18 reads it: the superblock at 64 KiB
// (fs/btrfs/disk-io.h:BTRFS_SUPER_INFO_OFFSET); logical addresses mapped to
// the device through the chunks, those of the chunk tree itself in the
// superblock's sys_chunk_array (fs/btrfs/volumes.c:btrfs_read_sys_array);
// a tree block a btrfs_header, then items (a leaf, level 0) or key pointers
// (a node), with a checksum of everything after the csum field
// (fs/btrfs/disk-io.c:csum_tree_block). Every number is little-endian, as
// on the x86-64 guest.

namespace dcfs {
namespace {

// fs/btrfs/disk-io.h:BTRFS_SUPER_INFO_OFFSET, which is not UAPI.
constexpr uint64_t kSuperblockOffset = uint64_t{64} * 1024;

absl::Status Unsupported(std::string_view what) {
  return absl::FailedPreconditionError(absl::StrCat("btrfs_root_item: ", what));
}

// A copy of the struct `T` at `offset` of `bytes`.
template <typename T>
absl::StatusOr<T> At(const std::vector<uint8_t> &bytes, size_t offset) {
  if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) {
    return Unsupported(absl::StrCat("a struct past the block at ", offset));
  }
  std::array<uint8_t, sizeof(T)> raw{};
  std::ranges::copy(std::span(bytes).subspan(offset, sizeof(T)), raw.begin());
  return std::bit_cast<T>(raw);
}

// The bytes of the struct `value`.
template <typename T>
std::array<uint8_t, sizeof(T)> BytesOf(const T &value) {
  return std::bit_cast<std::array<uint8_t, sizeof(T)>>(value);
}

// A chunk: logical bytes [start, start + length), a copy of them at each
// of `physical` on the one device.
struct Chunk {
  uint64_t start = 0;
  uint64_t length = 0;
  std::vector<uint64_t> physical;
};

// A leaf of a tree, read from `logical`.
struct Leaf {
  uint64_t logical = 0;
  std::vector<uint8_t> block;
};

// An item of a leaf, its data at `data` in the leaf's block.
struct Item {
  btrfs_item item = {};
  size_t data = 0;
};

// The items of `leaf`.
absl::StatusOr<std::vector<Item>> ItemsOf(const Leaf &leaf) {
  ASSIGN_OR_RETURN(btrfs_header header, At<btrfs_header>(leaf.block, 0));
  std::vector<Item> items;
  for (uint32_t i = 0; i < header.nritems; ++i) {
    ASSIGN_OR_RETURN(
        btrfs_item item,
        At<btrfs_item>(leaf.block, sizeof(header) + (i * sizeof(btrfs_item))));
    size_t data = sizeof(header) + item.offset;
    if (data > leaf.block.size() || leaf.block.size() - data < item.size) {
      return Unsupported("an item past its leaf");
    }
    items.push_back({.item = item, .data = data});
  }
  return items;
}

class Disk {
 public:
  explicit Disk(FileDescriptor fd) : fd_(std::move(fd)) {}

  absl::Status ReadSuperblock() {
    std::vector<uint8_t> bytes(sizeof(btrfs_super_block));
    RETURN_IF_ERROR(ReadFully(bytes, kSuperblockOffset));
    ASSIGN_OR_RETURN(super_, At<btrfs_super_block>(bytes, 0));
    if (super_.magic != BTRFS_MAGIC) return Unsupported("no btrfs magic");
    if (super_.csum_type != BTRFS_CSUM_TYPE_CRC32) {
      return Unsupported("a checksum other than crc32c");
    }
    std::span<const uint8_t> chunks =
        std::span(super_.sys_chunk_array).first(super_.sys_chunk_array_size);
    return AddChunks(std::vector<uint8_t>(chunks.begin(), chunks.end()));
  }

  // Every chunk item of the chunk tree.
  absl::Status ReadChunkTree() {
    ASSIGN_OR_RETURN(std::vector<Leaf> leaves, LeavesOf(super_.chunk_root));
    for (const Leaf &leaf : leaves) {
      ASSIGN_OR_RETURN(std::vector<Item> items, ItemsOf(leaf));
      for (const auto &[item, data] : items) {
        if (item.key.type != BTRFS_CHUNK_ITEM_KEY) continue;
        std::array<uint8_t, sizeof(btrfs_disk_key)> key = BytesOf(item.key);
        std::vector<uint8_t> array(key.begin(), key.end());
        auto begin = leaf.block.begin() + static_cast<ptrdiff_t>(data);
        array.insert(array.end(), begin, begin + item.size);
        RETURN_IF_ERROR(AddChunks(array));
      }
    }
    return absl::OkStatus();
  }

  absl::Status EditRootItem(uint64_t tree_id,
                            absl::FunctionRef<void(btrfs_root_item &)> edit) {
    ASSIGN_OR_RETURN(std::vector<Leaf> leaves, LeavesOf(super_.root));
    int found = 0;
    for (Leaf &leaf : leaves) {
      ASSIGN_OR_RETURN(std::vector<Item> items, ItemsOf(leaf));
      for (const auto &[item, data] : items) {
        if (item.key.objectid != tree_id ||
            item.key.type != BTRFS_ROOT_ITEM_KEY) {
          continue;
        }
        if (item.size != sizeof(btrfs_root_item)) {
          return Unsupported("a root item that is not full-size");
        }
        ASSIGN_OR_RETURN(btrfs_root_item root_item,
                         At<btrfs_root_item>(leaf.block, data));
        edit(root_item);
        std::ranges::copy(BytesOf(root_item),
                          leaf.block.begin() + static_cast<ptrdiff_t>(data));
        RETURN_IF_ERROR(WriteBlock(leaf.logical, leaf.block));
        ++found;
      }
    }
    if (found != 1) {
      return Unsupported(absl::StrCat(found, " root items of tree ", tree_id));
    }
    return BackingFsync(fd_);
  }

 private:
  absl::Status ReadFully(std::vector<uint8_t> &bytes, uint64_t offset) {
    ASSIGN_OR_RETURN(size_t read, BackingPread(fd_, bytes.data(), bytes.size(),
                                               static_cast<int64_t>(offset)));
    if (read != bytes.size()) return Unsupported("a short read");
    return absl::OkStatus();
  }

  // The chunks of `array`: each a disk key, then a btrfs_chunk whose last
  // member is its first stripe, then its other stripes.
  absl::Status AddChunks(const std::vector<uint8_t> &array) {
    for (size_t at = 0; at < array.size();) {
      ASSIGN_OR_RETURN(btrfs_disk_key key, At<btrfs_disk_key>(array, at));
      at += sizeof(key);
      ASSIGN_OR_RETURN(btrfs_chunk chunk, At<btrfs_chunk>(array, at));
      Chunk mapped = {
          .start = key.offset, .length = chunk.length, .physical = {}};
      size_t stripe_at = at + offsetof(btrfs_chunk, stripe);
      for (uint16_t i = 0; i < chunk.num_stripes; ++i) {
        ASSIGN_OR_RETURN(btrfs_stripe stripe,
                         At<btrfs_stripe>(array, stripe_at));
        if (stripe.devid != super_.dev_item.devid) {
          return Unsupported("a chunk on another device");
        }
        mapped.physical.push_back(stripe.offset);
        stripe_at += sizeof(btrfs_stripe);
      }
      chunks_.push_back(std::move(mapped));
      at = stripe_at;
    }
    return absl::OkStatus();
  }

  absl::StatusOr<const Chunk *> ChunkOf(uint64_t logical) const {
    for (const Chunk &chunk : chunks_) {
      if (logical >= chunk.start && logical - chunk.start < chunk.length) {
        return &chunk;
      }
    }
    return Unsupported(absl::StrCat("no chunk holds ", logical));
  }

  absl::StatusOr<std::vector<uint8_t>> ReadBlock(uint64_t logical) {
    ASSIGN_OR_RETURN(const Chunk *chunk, ChunkOf(logical));
    std::vector<uint8_t> block(super_.nodesize);
    RETURN_IF_ERROR(
        ReadFully(block, chunk->physical.front() + (logical - chunk->start)));
    return block;
  }

  // `block` with its checksum, at every copy of `logical`.
  absl::Status WriteBlock(uint64_t logical, std::vector<uint8_t> &block) {
    uint32_t csum = static_cast<uint32_t>(absl::ComputeCrc32c(
        std::string_view(reinterpret_cast<const char *>(block.data()),
                         block.size())
            .substr(BTRFS_CSUM_SIZE)));
    std::fill_n(block.begin(), BTRFS_CSUM_SIZE, 0);
    std::ranges::copy(BytesOf(csum), block.begin());
    ASSIGN_OR_RETURN(const Chunk *chunk, ChunkOf(logical));
    for (uint64_t physical : chunk->physical) {
      ASSIGN_OR_RETURN(size_t written,
                       BackingPwrite(fd_, block.data(), block.size(),
                                     static_cast<int64_t>(
                                         physical + (logical - chunk->start))));
      if (written != block.size()) return Unsupported("a short write");
    }
    return absl::OkStatus();
  }

  // The leaves of the tree whose root is at `logical`, the nodes' children
  // followed from a list of blocks still to read.
  absl::StatusOr<std::vector<Leaf>> LeavesOf(uint64_t logical) {
    std::vector<Leaf> leaves;
    std::vector<uint64_t> to_read = {logical};
    while (!to_read.empty()) {
      uint64_t at = to_read.back();
      to_read.pop_back();
      ASSIGN_OR_RETURN(std::vector<uint8_t> block, ReadBlock(at));
      ASSIGN_OR_RETURN(btrfs_header header, At<btrfs_header>(block, 0));
      if (header.level == 0) {
        leaves.push_back({.logical = at, .block = std::move(block)});
        continue;
      }
      for (uint32_t i = 0; i < header.nritems; ++i) {
        ASSIGN_OR_RETURN(
            btrfs_key_ptr pointer,
            At<btrfs_key_ptr>(block,
                              sizeof(header) + (i * sizeof(btrfs_key_ptr))));
        to_read.push_back(pointer.blockptr);
      }
    }
    return leaves;
  }

  FileDescriptor fd_;
  btrfs_super_block super_ = {};
  std::vector<Chunk> chunks_;
};

}  // namespace

absl::Status EditRootItem(std::string_view device, uint64_t tree_id,
                          absl::FunctionRef<void(btrfs_root_item &)> edit) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, device, O_RDWR));
  Disk disk(std::move(fd));
  RETURN_IF_ERROR(disk.ReadSuperblock());
  RETURN_IF_ERROR(disk.ReadChunkTree());
  return disk.EditRootItem(tree_id, edit);
}

}  // namespace dcfs
