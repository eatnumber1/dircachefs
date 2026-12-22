// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_ENVIRONMENT_H_
#define TEST_QEMU_ENVIRONMENT_H_

#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"

namespace dcfs {

// A process environment as a value: a test builds the one a child gets
// (ProgramSetting::environment with replace_environment) instead of changing
// its own with setenv(3), which is not thread-safe and leaks into the next
// test.
class Environment {
 public:
  Environment() = default;
  Environment(std::initializer_list<std::pair<std::string, std::string>> list)
      : variables_(list.begin(), list.end()) {}

  // From "NAME=value" strings, as in an envp: each splits at its first '='; a
  // string with none is a name with an empty value.
  static Environment FromAssignments(std::span<const std::string_view> list);
  static Environment FromAssignments(
      std::initializer_list<std::string_view> list) {
    return FromAssignments(std::span<const std::string_view>(list));
  }

  std::optional<std::string> Get(std::string_view name) const;

  // Copies with `name` set to `value`, or without `name`.
  Environment With(std::string_view name, std::string_view value) const;
  Environment Without(std::string_view name) const;

  // The variables, ordered by name.
  std::vector<std::pair<std::string, std::string>> Entries() const {
    return {variables_.begin(), variables_.end()};
  }

 private:
  absl::btree_map<std::string, std::string, std::less<>> variables_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_ENVIRONMENT_H_
