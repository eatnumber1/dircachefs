// Known-bad input of absent_value_default.query: each marked line reads an
// absent value as one that was there.
#include <stdlib.h>

#include <optional>
#include <string>
#include <vector>

std::optional<int> CounterOf(const char *name);
std::optional<std::string> TextOf(const char *name);
std::optional<bool> FlagOf(const char *name);
std::optional<std::vector<int>> RowsOf(const char *name);
int Measured();

struct Reading {
  long steps = 0;
};
std::optional<Reading> ReadingOf(const char *name);

int Zero() { return CounterOf("steps").value_or(0); }           // HIT
int MinusOne() { return CounterOf("steps").value_or(-1); }      // HIT
bool False() { return FlagOf("quiet").value_or(false); }        // HIT
std::string Empty() { return TextOf("log").value_or(""); }      // HIT
std::string Made() {
  return TextOf("log").value_or(std::string());  // HIT
}
std::vector<int> NoRows() {
  return RowsOf("steps").value_or(std::vector<int>{});  // HIT
}
Reading Nothing() { return ReadingOf("now").value_or(Reading{}); }  // HIT
int Held() {
  std::optional<int> steps = CounterOf("steps");
  return steps.value_or(0);  // HIT
}

int Parsed(const char *text) { return ::atoi(text); }  // HIT
long Unasked(const char *text) {
  return ::strtol(text, nullptr, 10);  // HIT
}

// A decision, not a stand-in: the default is measured, or has a name.
int Other() { return CounterOf("steps").value_or(Measured()); }
int Named(int before) { return CounterOf("steps").value_or(before); }
long Asked(const char *text, char *&end) { return ::strtol(text, &end, 10); }
Reading Known(long n) { return ReadingOf("now").value_or(Reading{n}); }
