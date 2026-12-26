// Known-bad input of constant_function.query: a function without parameters
// that returns a constant.
#include <string_view>

namespace dcfs {

enum class Kind { kFirst };
constexpr int kSeven = 7;

struct Pair {
  int first = 0;
  int second = 0;
};

constexpr int Folded() { return 3; }  // HIT

int Literal() { return 2; }  // HIT

int Negative() { return -2; }  // HIT

Kind Enumerator() { return Kind::kFirst; }  // HIT

int OfAConstant() { return kSeven + 1; }  // HIT

const char *Text() { return "text"; }  // HIT

std::string_view View() { return "view"; }  // HIT

Pair Empty() { return {}; }  // HIT

int OfAConstexprCall() { return Folded(); }  // HIT

namespace {
[[maybe_unused]] bool FileLocal() { return true; }  // HIT
}  // namespace

class Place {
 public:
  static Place Here() { return {}; }  // HIT
  int Fixed() const { return 4; }     // HIT

 private:
  Place() = default;
};

}  // namespace dcfs
