// Known-good input of const_local_value.query: locals that are not const
// values, and the const things the rule leaves to the reader.
#include <string>
#include <utility>

#include "absl/log/log.h"

namespace {

constexpr int kFileScopeLimit = 3;
const int kFileScopeConst = 4;

int Plain(int a) {
  int count = a + 1;
  return count;
}

int ConstexprLocal() {
  constexpr int kLimit = 5;
  return kLimit;
}

int StaticLocal() {
  static const int kTable = 6;
  return kTable;
}

int ConstReference(const int &a) {
  const int &alias = a;
  return alias;
}

std::string ConstReferenceToTemporary() {
  const std::string &name = std::string("name");
  return name;
}

const char *PointerToConst(const char *name) {
  const char *copy = name;
  return copy;
}

int ConstPointer(int *pointer) {
  int *const same = pointer;
  return *same;
}

int ConstPointerBehindAuto(int *pointer) {
  const auto same = pointer;
  return *same;
}

int ConstPointerBehindAlias(int *pointer) {
  using IntPointer = int *;
  const IntPointer same = pointer;
  return *same;
}

int ConstParameter(const int a) { return a; }

// The local that LOG_EVERY_N_SEC's expansion declares.
void LogsEveryMinute() { LOG_EVERY_N_SEC(WARNING, 60) << "once a minute"; }

// What gtest's EXPECT_* and ASSERT_* declare for themselves.
int GtestVariable(int a) {
  const int gtest_ar = a;
  return gtest_ar;
}

// The same four shapes the bad fixture reports, written the way the rule
// asks: constexpr, or not const.
int NonConstArray(int a) {
  int table[2] = {a, a + 1};
  return table[1];
}

int NonConstStructuredBinding(const std::pair<int, int> &pair) {
  auto [first, second] = pair;
  return first + second;
}

int NonConstLambda(int a) {
  auto add_one = [](int n) { return n + 1; };
  return add_one(a);
}

int ConstexprArray() {
  constexpr int kTable[2] = {1, 2};
  return kTable[1];
}

struct Holder {
  const int member = 7;
  static const int kStatic = 8;
};

int ConstMember(const Holder &holder) { return holder.member; }

}  // namespace

void UsesLog() { LogsEveryMinute(); }

int GoodUses(int a) {
  return Plain(a) + ConstexprLocal() + StaticLocal() + ConstReference(a) +
         ConstParameter(a) + GtestVariable(a) + NonConstArray(a) +
         NonConstStructuredBinding({a, a}) + NonConstLambda(a) +
         ConstexprArray() + kFileScopeLimit + kFileScopeConst +
         static_cast<int>(ConstReferenceToTemporary().size()) +
         static_cast<int>(*PointerToConst("x")) + ConstMember(Holder()) +
         Holder::kStatic + ConstPointer(&a) + ConstPointerBehindAuto(&a) +
         ConstPointerBehindAlias(&a);
}
