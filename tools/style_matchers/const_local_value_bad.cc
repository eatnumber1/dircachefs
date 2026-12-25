// Known-bad input of const_local_value.query.
#include <string>
#include <utility>

#include "absl/log/log.h"

struct Limits {
  int soft;
  int hard;
};

int ConstScalar(int a) {
  const int count = a + 1;  // HIT
  return count;
}

std::string ConstClass(int a) {
  const std::string path = std::to_string(a);  // HIT
  return path;
}

int ConstStruct() {
  const Limits limit = {1, 2};  // HIT
  return limit.soft;
}

int ConstAuto(int a) {
  const auto doubled = a * 2;  // HIT
  return doubled;
}

int ConstInRangeFor(const int (&values)[3]) {
  int total = 0;
  for (const int value : values) {  // HIT
    total += value;
  }
  return total;
}

template <typename T>
T ConstInTemplate(T value) {
  const T twice = value + value;  // HIT
  return twice;
}

int ConstInstantiated() { return ConstInTemplate(2); }

// An array of const values is a const value: the rule reaches it.
int ConstArray(int a) {
  const int table[2] = {a, a + 1};  // HIT
  return table[1];
}

// A structured binding declares one const object; the rule reaches it.
int ConstStructuredBinding(const std::pair<int, int> &pair) {
  const auto [first, second] = pair;  // HIT
  return first + second;
}

// A const closure is a const local value.
int ConstLambda(int a) {
  const auto add_one = [](int n) { return n + 1; };  // HIT
  return add_one(a);
}

// A local that a macro declares is reported where the macro is used.
#define DECLARE_CONST_LOCAL(name, value) const int name = value
int ConstFromMacro(int a) {
  DECLARE_CONST_LOCAL(from_macro, a);  // HIT
  return from_macro;
}

// A const local of a type behind an alias is one too.
using Count = int;

int ConstAliased(int a) {
  const Count counted = a + 1;  // HIT
  return counted;
}

// A const local in an argument of the logging macro is the author's.
void ConstInLogArgument() {
  LOG_EVERY_N_SEC(WARNING, 60) << [] {
    const int in_argument = 1;  // HIT
    return in_argument;
  }();
}
