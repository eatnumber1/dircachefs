// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_environment.h"

#include <optional>
#include <string>
#include <string_view>

#include "bedrock/syscalls_environment.h"
#include "gtest/gtest.h"

namespace dcfs {

std::optional<std::string> TestVariable(std::string_view name) {
  return bedrock::syscalls::getenv(name);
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
