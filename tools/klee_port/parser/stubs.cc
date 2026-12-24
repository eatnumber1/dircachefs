// EXPERIMENT (parser-proof-third-party): replacements for the bitcode only,
// linked over the originals with llvm-link --override. They make the text of a
// refusal, which is no part of the claim: the digits of a number, and the
// Status that carries the text. The product's code is not touched.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/numbers.h"
#include "dcfs/status.h"

namespace absl {
ABSL_NAMESPACE_BEGIN
namespace numbers_internal {
char *FastIntToBuffer(int32_t, char *buffer) {
  *buffer = '0';
  return buffer + 1;
}
char *FastIntToBuffer(uint32_t, char *buffer) {
  *buffer = '0';
  return buffer + 1;
}
char *FastIntToBuffer(int64_t, char *buffer) {
  *buffer = '0';
  return buffer + 1;
}
char *FastIntToBuffer(uint64_t, char *buffer) {
  *buffer = '0';
  return buffer + 1;
}
}  // namespace numbers_internal
ABSL_NAMESPACE_END
}  // namespace absl

namespace dcfs {
// The refusal: an error status, of the code dcfs gives (EIO's), with no text
// and no payload. Only `ok()` of it is the decoder's verdict.
absl::Status ProducedErrnoToStatus(int, std::string_view) {
  return absl::Status(absl::StatusCode::kInternal, "");
}
}  // namespace dcfs

// libc's memchr, which crux-llvm has no model of: the textbook loop. It is
// what libc++'s `find` of a character reaches (ArgReader::Name).
extern "C" void *proof_memchr(const void *s, int c, size_t n) __asm__("memchr");
extern "C" void *proof_memchr(const void *s, int c, size_t n) {
  const unsigned char *p = static_cast<const unsigned char *>(s);
  for (size_t i = 0; i < n; ++i) {
    if (p[i] == static_cast<unsigned char>(c)) {
      return const_cast<unsigned char *>(p + i);
    }
  }
  return nullptr;
}
