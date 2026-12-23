// Known-good input of kept_element_address.query: an address returned or used
// at once, a pointer the table holds copied out, an element of a table that
// keeps its elements in place (a node_hash_map, a std::unique_ptr value), and
// an address of an element of a table kept in a local.
#include <memory>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/node_hash_map.h"

struct Value {
  int number = 0;
  std::string text;
};

// A lookup: the caller uses the address at once.
Value *Lookup(absl::flat_hash_map<int, Value> &table, int key) {
  auto it = table.find(key);
  if (it == table.end()) return nullptr;
  return &it->second;
}

const Value *LookupAt(const absl::flat_hash_map<int, Value> &table, int key) {
  return &table.at(key);
}

class Keeper {
 public:
  explicit Keeper(absl::node_hash_map<int, Value> &nodes)
      : by_node_(&nodes[1]), by_owner_(owners_[1].get()), by_ref_(nodes[2]) {}

  // A pointer a table holds: the object lives elsewhere, whoever owns it.
  void CopyHeld(absl::flat_hash_map<int, Value *> &held, int key) {
    kept_ = held[key];
    all_.push_back(held.at(key));
    auto it = held.find(key);
    kept_ = it->second;
    all_.push_back(it->second);
  }

  // The value is behind a std::unique_ptr: it stays where it is.
  void Own(int key) {
    kept_ = owners_[key].get();
    all_.push_back(owners_.at(key).get());
  }

  // Used in the statement, and kept only in a local.
  int Use(absl::flat_hash_map<int, Value> &table, int key) {
    Value *local = &table[key];
    auto it = table.find(key);
    const Value *also = &it->second;
    return local->number + also->number;
  }

  // The address of a local, of a member, of a plain vector.
  void OwnAddresses(std::vector<Value> &values) {
    kept_ = &values[0];
    kept_ = &own_;
    all_.push_back(&values.front());
  }

 private:
  absl::flat_hash_map<int, std::unique_ptr<Value>> owners_;
  Value *by_node_;
  Value *by_owner_;
  Value &by_ref_;
  Value *kept_ = nullptr;
  Value own_;
  std::vector<Value *> all_;
};
