// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SORTED_KEYS_H_
#define DCFS_SORTED_KEYS_H_

#include <vector>

#include "absl/algorithm/container.h"

namespace dcfs {

// The keys of the hash table `table` (a set's elements, a map's keys), in
// ascending order. Where a walk of the table writes the cache database or
// calls the backing filesystem, it takes the keys from here: an absl hash
// table is seeded with the address of a static (absl/hash/internal/hash.h,
// MixingHashState::Seed, of `kSeed`), so its own order changes with ASLR and
// with the binary's layout, and the order of those writes must not. A copy
// and a sort per walk: the walks are a shutdown's and a sweep's, not a
// request's.
template <typename Table>
std::vector<typename Table::key_type> SortedKeys(const Table &table) {
  std::vector<typename Table::key_type> keys;
  keys.reserve(table.size());
  for (const auto &entry : table) {
    if constexpr (requires { entry.first; }) {
      keys.push_back(entry.first);
    } else {
      keys.push_back(entry);
    }
  }
  absl::c_sort(keys);
  return keys;
}

// Empties `table` one entry at a time in key order, so that the descriptors
// its values hold are closed in that order: the last close of an unlinked
// file evicts it, and that is the backing filesystem's metadata I/O (the
// order of a hash table's own clear follows the address, as SortedKeys says).
template <typename Table>
void EraseInOrder(Table &table) {
  for (const auto &key : SortedKeys(table)) table.erase(key);
}

}  // namespace dcfs

#endif  // DCFS_SORTED_KEYS_H_
