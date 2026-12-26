// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files that the tests over the style lint's real outputs are given. Their
// names come as arguments of the program: they are too many for a variable of
// the environment, which Linux ends at 128 KiB.
#ifndef DCFS_TOOLS_STYLE_TEST_ARGUMENTS_H_
#define DCFS_TOOLS_STYLE_TEST_ARGUMENTS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Keeps the arguments googletest left in `argv`, for the functions below.
void SetTestArguments(std::span<char *absl_nonnull> argv);

// The arguments that end in one of `suffixes`.
std::vector<std::string> ArgumentsWithSuffix(
    std::span<const std::string_view> suffixes);

// The text of the one argument that ends in `suffix`.
absl::StatusOr<std::string> ArgumentText(std::string_view suffix);

// The texts of the arguments that end in one of `suffixes`, by path below the
// workspace.
absl::StatusOr<absl::btree_map<std::string, std::string>> ArgumentTexts(
    std::span<const std::string_view> suffixes);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_TEST_ARGUMENTS_H_
