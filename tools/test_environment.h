// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A variable of a test's own environment.
#ifndef DCFS_TOOLS_TEST_ENVIRONMENT_H_
#define DCFS_TOOLS_TEST_ENVIRONMENT_H_

#include <optional>
#include <string>
#include <string_view>

namespace dcfs {

// The value of the variable `name` of this process, or nullopt if it is not
// set. For a variable a test may find unset.
std::optional<std::string> TestVariable(std::string_view name);

// The value of a variable the test needs: a test failure if it is not set
// (the value is then empty). A check that reads its input from it cannot pass
// without it.
std::string RequiredVariable(std::string_view name);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TEST_ENVIRONMENT_H_
