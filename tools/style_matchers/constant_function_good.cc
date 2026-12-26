// Known-good input of constant_function.query: constants, and functions that
// are not one.
#include <cstddef>
#include <string>
#include <vector>

namespace dcfs {

inline constexpr int kConstant = 2;

int Counted();
int counter = 0;

int OfAVariable() { return counter; }
int OfACall() { return Counted(); }
int OfAParameter(int value) { return value; }
int WithAnUnusedParameter(int) { return 1; }
int WithAnEffect() {
  ++counter;
  return 1;
}

// No constexpr variable can have these types.
std::string Text() { return "text"; }
std::vector<int> Numbers() { return {1, 2}; }

struct Named {
  std::string name;
};
Named HoldsAString() { return {"name"}; }

class Base {
 public:
  virtual ~Base() = default;
  virtual int Answer() const { return 1; }
  int field() const { return field_; }

 private:
  int field_ = 0;
};

class Derived : public Base {
 public:
  int Answer() const override { return 2; }
};

class Block {
 public:
  std::size_t size() const { return 16; }
};

}  // namespace dcfs

int main() { return 0; }
