// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The part of sysfs that dcfs/disk_counters.cc reads, for the proof of it
// (proof_only/sysfs_stubs.cc): some block devices, and a btrfs of two of them.
#ifndef TOOLS_PARSER_PROOF_SYSFS_GHOST_H_
#define TOOLS_PARSER_PROOF_SYSFS_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace dcfs {

// A disk with two partitions, another disk, a RAID over all three of these, and
// what is made of the RAID; and a disk that has nothing to do with them.
enum class Block : uint8_t { kSda, kSda1, kSda2, kSdb, kMd0, kDm0, kSdc };
constexpr size_t kBlocks = 7;  // the length of that list

constexpr size_t kMostSlaves = 3;  // chosen: more than two

struct BlockDevice {
  std::string_view name;
  std::string_view number;
  // In whose directory a partition's is.
  bool is_partition = false;
  // What it is made of, whether sysfs then has a directory for that or not.
  bool has_slaves = false;
  size_t made_of = 0;
  std::array<Block, kMostSlaves> slaves = {};
};

// chosen: the layouts above, with the numbers of such disks.
constexpr std::array<BlockDevice, kBlocks> kSysfs = {{
    {.name = "sda", .number = "8:0\n"},
    {.name = "sda1", .number = "8:1\n", .is_partition = true},
    {.name = "sda2", .number = "8:2\n", .is_partition = true},
    {.name = "sdb", .number = "8:16\n", .has_slaves = true},
    {.name = "md0",
     .number = "9:0\n",
     .has_slaves = true,
     .made_of = 3,
     .slaves = {Block::kSda1, Block::kSda2, Block::kSdb}},
    {.name = "dm-0",
     .number = "253:0\n",
     .has_slaves = true,
     .made_of = 1,
     .slaves = {Block::kMd0}},
    {.name = "sdc", .number = "8:32\n", .has_slaves = true},
}};

constexpr std::string_view kBtrfs = "0123abcd-0000-4000-8000-000000000001";
constexpr std::array kBtrfsMembers = {Block::kSdb, Block::kSda1};

struct SysfsGhost {
  // The calls so far, which of them fails (0 for none) and with which errno.
  int calls = 0;
  int fails_at = 0;
  int error = 0;
  // Whether that one was an open whose ENOENT says that there is none: no
  // partition, made of no others, or no btrfs.
  bool may_be_none = false;
  // The descriptors that are open, and that ever were.
  int open = 0;
  int numbers = 0;
  // The reads that each device has completed, one digit, and whether one is
  // under way.
  std::array<uint8_t, kBlocks> reads = {};
  std::array<bool, kBlocks> in_flight = {};
  // A device whose counters are another text; kBlocks for none.
  size_t garbled = kBlocks;
};
// Named proof_ so that llvm-extract keeps its definition (crux.bzl).
extern SysfsGhost g_sysfs __asm__("proof_sysfs");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SYSFS_GHOST_H_
