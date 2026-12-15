// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_ENVIRONMENT_OF_THIS_PROCESS_H_
#define TEST_QEMU_ENVIRONMENT_OF_THIS_PROCESS_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "test/qemu/environment.h"

namespace dcfs::testonly {

// The environment this process was started with, read from
// /proc/self/environ (getenv(3) is not thread-safe to read): empty when it
// started with none, an error only when the file cannot be read. A variable
// set after the start (setenv(3)) is not in it.
absl::StatusOr<Environment> EnvironmentOfThisProcess();

// The value of `name` in that environment: empty when it is unset or the
// environment cannot be read, as `Get(name).value_or("")` would say. For a
// test that names its files by variables (Bazel's `env`) and has no other use
// for the environment.
std::string EnvironmentValueOfThisProcess(std::string_view name);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_ENVIRONMENT_OF_THIS_PROCESS_H_
