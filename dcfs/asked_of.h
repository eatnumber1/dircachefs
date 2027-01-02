// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_ASKED_OF_H_
#define DCFS_ASKED_OF_H_

#include <cstdint>

#include "absl/container/flat_hash_map.h"
#include "bedrock/sharded.h"
#include "dcfs/lifetime.h"

namespace dcfs {

// Of the objects that the kernel holds, what it has asked of each: bits, whose
// meaning is the caller's. So this grows with the kernel's inode cache at most.
//
// The table is in parts, each with a mutex that is held for one lookup. Threads
// that ask of one object, as when many list one directory, want the same part,
// and wait for each other that long.
class AskedOf {
 public:
  // Notes that the kernel asks for `asks` of `id`: whether it had asked for
  // none of it.
  bool FirstTime(Ino id, uint8_t asks);

  // The kernel holds `id` no more.
  void Forget(Ino id);

 private:
  bedrock::Sharded<absl::flat_hash_map<Ino, uint8_t>> asked_;
};

}  // namespace dcfs

#endif  // DCFS_ASKED_OF_H_
