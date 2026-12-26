// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The span of a list of pointers that ends with a null one, such as main's
// envp.
#ifndef TEST_QEMU_NULL_TERMINATED_SPAN_H_
#define TEST_QEMU_NULL_TERMINATED_SPAN_H_

#include <cstddef>
#include <span>

#include "bedrock/span_of.h"

namespace dcfs {

// The entries of `list` before its null one (the null is not in the span).
// `list` is the one main hands over, whose end is its null entry.
template <typename T>
std::span<T *> NullTerminatedSpan(T **list) {
  size_t count = 0;
  while (SpanOf(list, count + 1)[count] != nullptr) ++count;
  return SpanOf(list, count);
}

}  // namespace dcfs

#endif  // TEST_QEMU_NULL_TERMINATED_SPAN_H_
