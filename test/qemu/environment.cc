// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/environment.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs::testonly {

Environment Environment::FromAssignments(
    std::span<const std::string_view> list) {
  Environment environment;
  for (std::string_view assignment : list) {
    size_t equals = assignment.find('=');
    environment.variables_[std::string(assignment.substr(0, equals))] =
        equals == std::string_view::npos
            ? std::string()
            : std::string(assignment.substr(equals + 1));
  }
  return environment;
}

std::optional<std::string> Environment::Get(std::string_view name) const {
  auto found = variables_.find(name);
  if (found == variables_.end()) return std::nullopt;
  return found->second;
}

Environment Environment::With(std::string_view name,
                              std::string_view value) const {
  Environment copy = *this;
  copy.variables_[std::string(name)] = std::string(value);
  return copy;
}

Environment Environment::Without(std::string_view name) const {
  Environment copy = *this;
  if (auto found = copy.variables_.find(name); found != copy.variables_.end()) {
    copy.variables_.erase(found);
  }
  return copy;
}

}  // namespace dcfs::testonly
