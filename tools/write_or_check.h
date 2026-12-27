// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command line of a tool that writes files of the checkout, or checks that
// they are as it writes them: `--write | --check [--root=DIR] ARGUMENT...`.
#ifndef DCFS_TOOLS_WRITE_OR_CHECK_H_
#define DCFS_TOOLS_WRITE_OR_CHECK_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

struct WriteOrCheck {
  bool write = false;  // or check
  std::string root;
  std::vector<std::string> arguments;  // the others, in order
};

// Without --root the checkout is that of the caller of `bazel run`. An error is
// InvalidArgument: neither mode or both, an unknown option, or no checkout.
absl::StatusOr<WriteOrCheck> ParseWriteOrCheck(
    std::span<const std::string_view> args);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WRITE_OR_CHECK_H_
