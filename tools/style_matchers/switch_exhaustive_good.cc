// Known-good input of switch_exhaustive.query: every enumerator of an enum of
// ours and no default; a default on a switch over an integer, a char or an
// enum of another library; the switch inside googletest's death-test macro.
#include <fcntl.h>

#include <cstddef>

enum class Color { kRed, kGreen };

int Exhaustive(Color color) {
  switch (color) {
    case Color::kRed:
      return 1;
    case Color::kGreen:
      return 2;
  }
  return 0;
}

int DefaultOnInteger(int number) {
  switch (number) {
    case 1:
      return 1;
    default:
      return 0;
  }
}

int DefaultOnChar(char letter) {
  switch (letter) {
    case 'a':
      return 1;
    default:
      return 0;
  }
}

int DefaultOnAnEnumOfTheStandardLibrary(std::byte value) {
  switch (value) {
    case std::byte{0}:
      return 1;
    default:
      return 0;
  }
}

// googletest's macro switches over DeathTest::AssumeRole() without a default.
struct DeathTest {
  int AssumeRole() const { return 1; }
};
#define GTEST_DEATH_TEST_(test, statement) \
  switch ((test)->AssumeRole()) {          \
    case 1:                                \
      statement;                           \
  }                                        \
  static_assert(true)

void ADeathTest(const DeathTest *test) { GTEST_DEATH_TEST_(test, return); }
