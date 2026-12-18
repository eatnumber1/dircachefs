// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The generator of the table of test inputs a cmdline may change: it turns
// tools/weakens_input_keys.txt into the C++ source of WeakensInputKeyTable
// (weakens_input_keys.h), and refuses a table that does not fit, so that a
// malformed line fails the build.
#ifndef DCFS_TOOLS_WEAKENS_INPUT_KEYS_GEN_H_
#define DCFS_TOOLS_WEAKENS_INPUT_KEYS_GEN_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The source of the table of `text`: lines `key | direction | why`, with `#`
// lines and blank lines apart. A line that is not one, an unknown direction,
// a key twice and a table with no key are refusals of the form
// "WHAT; fix: FIX; see RULE".
absl::StatusOr<std::string> GenerateInputKeys(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_INPUT_KEYS_GEN_H_
