// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A variable of a test's own environment, read through tools/base/environment.h
// (getenv(3) is refused by the style checks: char_pointer_string and
// concurrency-mt-unsafe).
#ifndef DCFS_TOOLS_TEST_ENVIRONMENT_H_
#define DCFS_TOOLS_TEST_ENVIRONMENT_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The value of `name` in `environment` as ReadEnvironment returned it:
// nullopt if it is not set, an error if the environment could not be read.
absl::StatusOr<std::optional<std::string>> EnvironmentVariableOf(
    const absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
        &environment,
    std::string_view name);

// `variable` as it is, or nullopt with a test failure if it is an error: an
// environment that cannot be read is not an unset variable.
std::optional<std::string> VariableOrFail(
    const absl::StatusOr<std::optional<std::string>> &variable);

// The value of the variable `name` of this process, or nullopt if it is not
// set. A test failure if the environment cannot be read. For a variable a
// test may find unset.
std::optional<std::string> TestVariable(std::string_view name);

// The value of a variable the test needs: a test failure if it is not set or
// the environment cannot be read (the value is then empty). A check that
// reads its input from it cannot pass without it.
std::string RequiredVariable(std::string_view name);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TEST_ENVIRONMENT_H_
