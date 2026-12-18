// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test inputs a `cmdline` of a BUILD target may change without the
// weakens check asking for a trailer (tools/weakens_input_keys.txt, read by
// weakens_input_keys_gen at build time).
#ifndef DCFS_TOOLS_WEAKENS_INPUT_KEYS_H_
#define DCFS_TOOLS_WEAKENS_INPUT_KEYS_H_

#include <span>
#include <string_view>

namespace dcfs {

// How a key's value may change and stay free. `grows`: a non-negative
// integer that becomes a larger one. `gains`: a comma-separated list that
// keeps every element and may add some.
enum class InputDirection { kGrows, kGains };

struct InputKey {
  std::string_view key;
  InputDirection direction;
};

// The table of this build, generated from tools/weakens_input_keys.txt: the
// history gate runs the base's build of the tool on a range, so the table in
// force is the base's.
std::span<const InputKey> WeakensInputKeyTable();

}  // namespace dcfs

#endif  // DCFS_TOOLS_WEAKENS_INPUT_KEYS_H_
