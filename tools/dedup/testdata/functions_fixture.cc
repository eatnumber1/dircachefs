// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fixture of //tools/dedup:defined_functions_test, which parses it and compares
// each function, its lines and its tokens.
#include "tools/dedup/testdata/functions_fixture.h"

namespace outer {
namespace {

int Declared(int value);

int Literals(int value) {
  const char *text = "a \" b";  // a comment
  return value + 0x1F + 'c' + (text == nullptr ? 1 : outer::Declared(2));
}

int Declared(int value) { return value; }

}  // namespace

struct Record {
  Record() = default;
  explicit Record(int first) : first_(first) {}
  int Sum() const;
  int first_ = 0;
};

int Record::Sum() const {
  auto twice = [](int value) { return 2 * value; };
  return twice(first_);
}

template <typename T>
T Same(T value) {
  return value;
}

int Use() { return Same<int>(Literals(1)) + Same<long>(2) + Record(1).Sum(); }

int Qualified() {
  int Record::*field = &Record::first_;
  return ::outer::Use() + Record(1).*field;
}

}  // namespace outer

// What TEST(Suite, Name) makes.
struct Suite_Name_Test {
  static void TestBody();
};
void Suite_Name_Test::TestBody() { InHeader(); }
