// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_MSAN_H_
#define BEDROCK_MSAN_H_

#include <cstddef>

#if __has_feature(memory_sanitizer)
#include <sanitizer/msan_interface.h>
#endif

namespace bedrock {

// Says to MemorySanitizer that the kernel wrote [`start`, `start` + `size`):
// the bytes it wrote and no more, so that a byte the kernel left alone still
// reports. The syscall layer calls it after each call whose out-parameter
// MemorySanitizer has no interceptor for (a raw syscall(2)); no other code
// does. In a build without MemorySanitizer it does nothing.
inline void KernelWrote([[maybe_unused]] const void *start,
                        [[maybe_unused]] size_t size) {
#if __has_feature(memory_sanitizer)
  __msan_unpoison(start, size);
#endif
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_MSAN_H_
