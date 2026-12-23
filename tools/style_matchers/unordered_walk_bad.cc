// Known-bad input of unordered_walk.query: a walk of a hash table in its
// own order, in each form the matcher knows.
#include <algorithm>
#include <iterator>
#include <ranges>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "absl/strings/str_join.h"

struct Holder {
  absl::flat_hash_map<int, std::string> by_id;
};

void Walks(const Holder &holder, absl::flat_hash_set<int> &ids,
           absl::node_hash_map<int, int> &nodes,
           std::unordered_map<int, int> &plain, std::vector<int> &out) {
  for (int id : ids) out.push_back(id);  // HIT
  for (const auto &[id, name] : holder.by_id) out.push_back(id);  // HIT
  for (auto &[id, n] : nodes) out.push_back(n);  // HIT
  for (auto &[id, n] : plain) out.push_back(n);  // HIT
  for (auto it = ids.begin(); it != ids.end(); ++it) {  // HIT
    out.push_back(*it);
  }
  out.assign(ids.cbegin(), ids.cend());  // HIT
  absl::c_for_each(ids, [&](int id) { out.push_back(id); });  // HIT
  absl::erase_if(ids, [&](int id) { return id < 0; });  // HIT
  std::erase_if(plain, [&](const auto &p) { return p.second < 0; });  // HIT
}

void PointerWalk(absl::flat_hash_set<int> *ids, std::vector<int> &out) {
  out.assign(ids->begin(), ids->end());  // HIT
}

// A class derived from a table is one.
struct Derived : absl::flat_hash_map<int, int> {};

// The multi variants are tables too.
void MoreTables(Derived &derived, std::unordered_multimap<int, int> &multi,
                std::unordered_multiset<int> &multiset,
                std::vector<int> &out) {
  for (const auto &[key, value] : derived) out.push_back(key);  // HIT
  for (const auto &[key, value] : multi) out.push_back(key);  // HIT
  for (int id : multiset) out.push_back(id);  // HIT
}

// A function of ours that walks the table it is passed: reported at its walk,
// not at the calls.
void WalksParameter(const absl::flat_hash_set<int> &ids,
                    std::vector<int> &out) {
  for (int id : ids) out.push_back(id);  // HIT
}

// A function template of ours that walks a generic range: reported where it is
// instantiated with a table.
template <typename Range>
void WalksAny(const Range &range, std::vector<int> &out) {
  for (const auto &element : range) out.push_back(element);  // HIT
}

// A walk whose begin() is called inside a library header: a call passing the
// whole table into code that is not ours.
void PassedTables(absl::flat_hash_set<int> &ids,
                  absl::flat_hash_map<int, int> &by_id,
                  std::vector<int> &out, std::string &text) {
  text = absl::StrJoin(ids, ", ");  // HIT
  std::ranges::for_each(ids, [&](int id) { out.push_back(id); });  // HIT
  for (int key : std::views::keys(by_id)) out.push_back(key);  // HIT
  auto first = std::begin(ids);  // HIT
  out.push_back(*first);
  WalksParameter(ids, out);
  WalksAny(ids, out);
}

// A table behind an alias: at namespace scope, as a class member, behind a
// second alias, through a pointer, and handed whole to library code.
using AliasedTable = absl::flat_hash_map<int, int>;
using DoubleAlias = AliasedTable;
using AliasedSet = absl::flat_hash_set<int>;

struct AliasHolder {
  using Member = absl::flat_hash_set<int>;
  Member members;
  AliasedTable table;
};

void AliasWalks(AliasedTable &table, DoubleAlias &twice, AliasedSet *pointer,
                AliasHolder &holder, std::vector<int> &out,
                std::string &text) {
  for (const auto &[key, value] : table) out.push_back(key);  // HIT
  for (const auto &[key, value] : twice) out.push_back(key);  // HIT
  for (int id : holder.members) out.push_back(id);  // HIT
  for (const auto &[key, value] : holder.table) out.push_back(key);  // HIT
  out.assign(pointer->begin(), pointer->end());  // HIT
  text = absl::StrJoin(*pointer, ", ");  // HIT
  std::ranges::for_each(twice, [&](const auto &entry) {  // HIT
    out.push_back(entry.first);
  });
}
