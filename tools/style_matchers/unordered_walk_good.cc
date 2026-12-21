// Known-good input of unordered_walk.query: lookups, inserts and erases by
// key, and a walk of a sorted copy (a vector), which is not a walk of a table.
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"

std::vector<int> SortedIds(const std::set<int> &ids) {
  return std::vector<int>(ids.begin(), ids.end());
}

void NoWalks(absl::flat_hash_map<int, std::string> &by_id,
             absl::flat_hash_set<int> &ids, std::map<int, int> &ordered,
             std::vector<int> &out) {
  if (by_id.contains(1) && ids.find(2) != ids.end()) out.push_back(1);
  by_id.erase(3);
  ids.insert(4);
  out.push_back(static_cast<int>(by_id.size()));
  for (const auto &[key, value] : ordered) out.push_back(value);
  std::vector<int> sorted(out.begin(), out.end());
  std::sort(sorted.begin(), sorted.end());
  for (int id : sorted) out.push_back(id);
}

// A table passed to what is order-free: its own operations, a comparison, a
// swap, a move, and a size.
void OrderFree(absl::flat_hash_set<int> &ids, absl::flat_hash_set<int> &other,
               absl::flat_hash_set<int> &moved, std::vector<int> &out) {
  out.push_back(ids == other ? 1 : 0);
  out.push_back(ids != other ? 1 : 0);
  ids.swap(other);
  std::swap(ids, other);
  moved = std::move(ids);
  absl::flat_hash_set<int> copy(other);
  copy = other;
  out.push_back(static_cast<int>(std::size(copy)));
  absl::flat_hash_map<int, int> by_id;
  ++by_id[1];
  by_id[2] = by_id[1];
  out.push_back(static_cast<int>(copy.count(1)));
}

template <typename Table>
std::vector<typename Table::key_type> SortedKeys(const Table &table);

// The sorted copy of a table, and a walk of that.
void SortedWalk(absl::flat_hash_set<int> &ids, std::vector<int> &out) {
  for (int id : SortedKeys(ids)) out.push_back(id);
}

// A function of ours that only looks up in the table it is passed: the call
// is not reported, and its body has no walk.
bool Has(const absl::flat_hash_set<int> &ids, int id) {
  return ids.contains(id);
}

struct Finder {
  explicit Finder(const absl::flat_hash_set<int> &ids) : found(ids.size()) {}
  size_t found;
};

void CallsOfOurs(absl::flat_hash_set<int> &ids, std::vector<int> &out) {
  if (Has(ids, 1)) out.push_back(1);
  Finder finder(ids);
  out.push_back(static_cast<int>(finder.found));
}
