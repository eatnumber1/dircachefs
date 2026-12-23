// Known-bad input of switch_exhaustive.query: a `default` on a switch over an
// enum of ours (the default is reported), and no `default` on a switch over
// anything else (the switch is reported).
#include <cstdint>

enum class Color { kRed, kGreen };
enum Plain { kOne, kTwo };

int DefaultOnOurs(Color color) {
  switch (color) {
    case Color::kRed:
      return 1;
    default:  // HIT
      return 2;
  }
}

int DefaultOnPlainOurs(Plain plain) {
  switch (plain) {
    case kOne:
      return 1;
    default:  // HIT
      return 2;
  }
}

int NoDefaultOnInteger(int number) {
  switch (number) {  // HIT
    case 1:
      return 1;
  }
  return 0;
}

int NoDefaultOnChar(char letter) {
  switch (letter) {  // HIT
    case 'a':
      return 1;
  }
  return 0;
}

int NoDefaultOnWiderInteger(uint64_t number) {
  switch (number) {  // HIT
    case 1:
      return 1;
  }
  return 0;
}

// An enum of ours and an integer, each behind an alias.
using ColorAlias = Color;
using Number = int;

int DefaultOnAliasedOurs(ColorAlias color) {
  switch (color) {
    case Color::kRed:
      return 1;
    default:  // HIT
      return 2;
  }
}

int NoDefaultOnAliasedInteger(Number number) {
  switch (number) {  // HIT
    case 1:
      return 1;
  }
  return 0;
}

// A switch of ours inside the statement of a death test. googletest's own,
// around it, is not reported (switch_exhaustive_good.cc).
struct DeathTest {
  int AssumeRole() const { return 1; }
};
#define GTEST_DEATH_TEST_(statement) \
  switch (DeathTest().AssumeRole()) { \
    case 1:                           \
      statement;                      \
  }                                   \
  static_assert(true)

void InsideADeathTestsStatement(int number) {
  GTEST_DEATH_TEST_({
    switch (number) {  // HIT
      case 1:
        return;
    }
  });
}
