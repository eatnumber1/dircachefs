// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The source of not_self_contained_fixture, there only so that the target has
// one (the style lint parses the headers of a target that has a source file).
// It does not compile either: it includes the header first, which lacks
// size_t. The target is manual, and its clang-tidy output is not read.
#include "tools/warnings/testonly/not_self_contained.h"

#include <cstddef>

namespace dcfs {
size_t NotSelfContained() { return 0; }
}  // namespace dcfs
