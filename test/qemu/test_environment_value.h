// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_TEST_ENVIRONMENT_VALUE_H_
#define TEST_QEMU_TEST_ENVIRONMENT_VALUE_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs::testonly {

// The value of the variable `name` of the test's environment (empty when it
// is unset). A test that cannot read its environment fails, here, and gets "":
// what it checks then fails or says so, instead of passing on nothing.
inline std::string TestEnvironmentValue(std::string_view name) {
  absl::StatusOr<std::string> value = EnvironmentValueOfThisProcess(name);
  if (!value.ok()) {
    ADD_FAILURE() << "the environment of the test: " << value.status();
    return "";
  }
  return *value;
}

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_TEST_ENVIRONMENT_VALUE_H_
