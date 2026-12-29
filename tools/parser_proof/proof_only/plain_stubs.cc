// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the code of a request calls that decides nothing: the close of a
// descriptor, the text of a line of the log and of an error, whether bytes
// differ, and the guard of a function's static. For the proofs that link it
// over dcfs beside log_stubs.cc.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"

namespace dcfs {

// The linker resolves the names that are given by `__asm__`, and each returns
// the type that its symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)
absl::Status CloseIt(FileDescriptor &&) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseIt(FileDescriptor &&fd) {
  std::move(fd).Leak();
  return absl::OkStatus();
}

// A status that gets a payload stays the code that it is, not a pointer to one
// with a text, which crux cannot join with a code (absl/status/status.h,
// Status::SetPayload).
void *absl_nonnull StillInlined(uintptr_t status) __asm__(
    "_ZN4absl12lts_202608176Status15PrepareToModifyEm");
void *absl_nonnull StillInlined(uintptr_t status) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr): nothing looks behind it
  return reinterpret_cast<void *>(status);
}

// Whether two runs of bytes differ: a handle's, or a name's.
int BytesDiffer(const void *absl_nonnull a, const void *absl_nonnull b,
                size_t size) __asm__("bcmp");
int BytesDiffer(const void *absl_nonnull a, const void *absl_nonnull b,
                size_t size) {
  std::span<const uint8_t> of_a = SpanOf(static_cast<const uint8_t *>(a), size);
  std::span<const uint8_t> of_b = SpanOf(static_cast<const uint8_t *>(b), size);
  for (size_t at = 0; at < size; ++at) {
    if (of_a[at] != of_b[at]) return 1;
  }
  return 0;
}

// Of a line of the log (log_stubs.cc), a time in it too.
std::string FormatNothing(std::string_view, std::span<const void *>) __asm__(
    "_ZN4absl12lts_2026081719str_format_internal10FormatPackENS1_"
    "21UntypedFormatSpecImplENS0_4SpanIKNS1_13FormatArgImplEEE");
std::string FormatNothing(std::string_view, std::span<const void *>) {
  return {};
}
void *absl_nonnull
LogUnsignedLong(void *absl_nonnull message, const uint64_t &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIyEERS2_RKT_");
void *absl_nonnull LogUnsignedLong(void *absl_nonnull message,
                                   const uint64_t &) {
  return message;
}

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

}  // namespace dcfs
