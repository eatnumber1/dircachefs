// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A variable of a test's own environment, read through tools/environment.h
// (getenv(3) is refused by the style checks: char_pointer_string and
// concurrency-mt-unsafe).
#ifndef DCFS_TOOLS_TEST_ENVIRONMENT_H_
#define DCFS_TOOLS_TEST_ENVIRONMENT_H_

#include <optional>
#include <string>
#include <string_view>

namespace dcfs::tools {

// The value of the variable `name` of this process, or nullopt if it is not
// set (or the environment cannot be read).
std::optional<std::string> TestVariable(std::string_view name);

}  // namespace dcfs::tools

#endif  // DCFS_TOOLS_TEST_ENVIRONMENT_H_
