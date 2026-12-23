// Known-good input of char_pointer_string.query: strings are std::string and
// std::string_view; a byte buffer is a span or an array; the entry point's own
// argv is the boundary.
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"

struct Holder {
  std::string name;
  std::string_view label;
  char buffer[16];
  std::array<char, 16> bytes;
  std::vector<std::string> strings;
  std::vector<unsigned char *> raw_pointers;
  std::vector<void *> opaque_pointers;
  std::array<std::string_view, 2> views;
  unsigned char *raw;
  const signed char *signed_raw;
  void *opaque;
  std::span<const std::string_view> names;
};

std::string_view Returned();
std::optional<std::string_view> Source();
void Parameter(std::string_view name, std::span<char> buffer,
               std::optional<std::string_view> source);
void Names(std::span<const std::string_view> names, const unsigned char *bytes,
           const void *opaque);

template <typename T>
struct Box {
  T value;
  T Get(T fallback) const { return value == fallback ? value : fallback; }
};

template <typename T>
T Identity(T value) {
  T copy = value;
  return copy;
}

void GoodInstantiated() {
  Box<std::string_view> box{"box"};
  (void)box.Get("fallback");
  (void)Identity("identity");
}

// A macro that declares a local from its arguments (ret_check.h's
// RET_CHECK_EQ does, with a string literal as the right operand, so the local
// holds a const char *): the code does not write that type.
#define COMPARE_OPERANDS(lhs, rhs)                     \
  if (auto dcfs_rc_ops_eq = std::pair{(lhs), (rhs)};   \
      dcfs_rc_ops_eq.first == dcfs_rc_ops_eq.second) { \
  }

void GoodMacroLocal(std::string_view state) {
  COMPARE_OPERANDS(state, "unknown")
}

void GoodLocals() {
  const std::string_view local = "local";
  std::string copy(local);
  char buffer[16] = {};
  unsigned char byte = 0;
  unsigned char *bytes = &byte;
  const std::array<std::string_view, 2> table = {"a", "b"};
  CHECK_GT(copy.size(), 0u);
  (void)copy;
  (void)buffer;
  (void)bytes;
  (void)table;
}

// The entry point's own parameters are the boundary (declared, not defined: a
// fixture library has one main already; the span of argv, made in main, is
// char_pointer_string_exempt.cc).
int main(int argc, char **argv);
