// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdicts of guest/memory.sh over the numbers it measured: a pure
// function, so that a host test gives it made-up measurements.
#ifndef TEST_QEMU_GUEST_MEMORY_VERDICTS_H_
#define TEST_QEMU_GUEST_MEMORY_VERDICTS_H_

#include <cstdint>
#include <string>
#include <vector>

namespace dcfs::testonly {

// What guest/memory.sh measured, in KiB unless named otherwise.
struct MemoryMeasures {
  // Whether dcfs is the sanitized build.
  bool asan = false;
  // The entries of the tree; more than zero.
  int64_t entries = 0;
  // What a find over the whole tree added to dcfs's RSS.
  int64_t grew_kib = 0;
  // The most bytes one entry may cost in a plain build.
  int64_t bytes_per_inode_limit = 0;
  // A fresh dcfs's RSS, after the find over the first half, after the drop
  // that follows, and after the find over the second half and its drop.
  int64_t rss_fresh = 0;
  int64_t rss_first_half = 0;
  int64_t rss_first_dropped = 0;
  int64_t rss_second_dropped = 0;
};

struct MemoryVerdict {
  enum class Kind { kPass, kFail, kSkip };
  std::string name;
  Kind kind = Kind::kPass;
  // Why a verdict is a fail or a skip; empty for a pass.
  std::string reason;
};

// What a find added per entry, in bytes.
int64_t BytesPerInode(const MemoryMeasures &measures);

// The verdicts, in the order guest/memory.sh prints them: find-grows-rss,
// bytes-per-inode, second-tree.
std::vector<MemoryVerdict> MemoryVerdicts(const MemoryMeasures &measures);

// The TEST line of guest/lib.sh's pass, fail and skip, with its newline.
std::string FormatVerdict(const MemoryVerdict &verdict);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_MEMORY_VERDICTS_H_
