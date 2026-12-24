// Known-bad input of static_new_state.query: a variable with static storage
// made by `new` (a pointer, or a reference to the leaked object), at
// namespace scope, as a static local, and of a type behind an alias.
#include <deque>
#include <map>

namespace dcfs {

using Faults = std::deque<int>;

std::map<int, int> *global_table = new std::map<int, int>();  // HIT

Faults &Pending() {
  static Faults *faults = new Faults();  // HIT
  return *faults;
}

std::deque<int> &Errors() {
  static std::deque<int> &errors = *new std::deque<int>();  // HIT
  return errors;
}

}  // namespace dcfs
