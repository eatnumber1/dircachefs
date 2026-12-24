// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_environment.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "tools/base/environment.h"

namespace dcfs {

absl::StatusOr<std::optional<std::string>> EnvironmentVariableOf(
    const absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
        &environment,
    std::string_view name) {
  if (!environment.ok()) return environment.status();
  auto found = environment->find(name);
  if (found == environment->end()) return std::nullopt;
  return found->second;
}

std::optional<std::string> VariableOrFail(
    const absl::StatusOr<std::optional<std::string>> &variable) {
  if (!variable.ok()) {
    ADD_FAILURE() << "cannot read the environment: " << variable.status();
    return std::nullopt;
  }
  return *variable;
}

std::optional<std::string> TestVariable(std::string_view name) {
  return VariableOrFail(EnvironmentVariableOf(ReadEnvironment(), name));
}

std::string RequiredVariable(std::string_view name) {
  std::optional<std::string> value = TestVariable(name);
  if (!value.has_value()) {
    ADD_FAILURE() << "the variable " << name << " is not set";
    return "";
  }
  return *value;
}

}  // namespace dcfs
