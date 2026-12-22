// Known-good input of banned_std.query: Abseil's versions, and the std::
// types that are not banned.
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"

absl::AnyInvocable<void()> good_callback;
absl::flat_hash_map<int, int> good_table;
absl::flat_hash_set<int> good_members;
absl::btree_map<int, int> good_ordered_table;
absl::btree_set<int> good_ordered_members;
std::vector<std::string> good_names;

absl::Time GoodLater(absl::Time start) { return start + absl::Seconds(1); }

std::string GoodText(int n) { return absl::StrCat(n); }

bool GoodParse(const std::string &text, int &out) {
  return absl::SimpleAtoi(text, &out);
}

int GoodBound(int b) {
  auto add_one = [](int c) { return 1 + c; };
  return add_one(b);
}
