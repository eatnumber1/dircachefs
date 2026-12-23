// Known-bad input of kept_element_address.query: the address of an element
// of a table that moves its elements, kept in a member or in a member
// container, in each form the matcher knows.
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"

struct Value {
  int number = 0;
  std::string text;
};

using Index = absl::btree_map<std::string, Value>;

class Keeper {
 public:
  explicit Keeper(absl::flat_hash_map<int, Value> &table)
      : by_ctor_(&table[1]),  // HIT
        by_find_(&table.find(2)->second),  // HIT
        by_ref_(table[3]) {}  // HIT

  void Assign(absl::flat_hash_map<int, Value> &table, int key) {
    kept_ = &table[key];  // HIT
    kept_ = &table.at(key);  // HIT
    auto it = table.find(key);
    kept_ = &it->second;  // HIT
    kept_pair_ = &*it;  // HIT
    kept_ = std::addressof(it->second);  // HIT
    this->number_ = &it->second.number;  // HIT
    all_[key] = &it->second;  // HIT
    kept_ = &ordered_[key];  // HIT
    kept_ = &index_[name_];  // HIT
    Index *pointer = &index_;
    kept_ = &pointer->at(name_);  // HIT
    kept_ = &table_of_strings_[std::string(1, static_cast<char>(key))];  // HIT
  }

  void Collect(absl::flat_hash_map<int, Value> &table,
               absl::btree_map<int, Value> &ordered,
               absl::flat_hash_set<std::string> &names) {
    all_vector_.push_back(&table[1]);  // HIT
    all_vector_.push_back(&ordered.begin()->second);  // HIT
    all_vector_.emplace_back(&ordered.at(2));  // HIT
    auto inserted = table.try_emplace(4);
    all_vector_.push_back(&inserted.first->second);  // HIT
    all_names_.push_back(&*names.begin());  // HIT
  }

 private:
  Value *by_ctor_;
  Value *by_find_;
  Value &by_ref_;
  Value *kept_ = nullptr;
  std::pair<const int, Value> *kept_pair_ = nullptr;
  int *number_ = nullptr;
  Index index_;
  std::string name_;
  absl::btree_map<int, Value> ordered_;
  absl::btree_map<std::string, Value> table_of_strings_;
  absl::flat_hash_map<int, Value *> all_;
  std::vector<Value *> all_vector_;
  std::vector<const std::string *> all_names_;
  Value *member_default_ = &Global()[0];  // HIT

  static absl::flat_hash_map<int, Value> &Global();
};
