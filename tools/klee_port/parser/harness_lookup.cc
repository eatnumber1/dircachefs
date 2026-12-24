// EXPERIMENT (parser-proof-third-party): crux-llvm harness, LOOKUP.
// For each n from N_LO to N_HI every byte is symbolic (len is assumed n,
// total_extlen 0, opcode LOOKUP). The row is `cstr`: the name is the bytes up
// to the first NUL, which must be the last byte of the message.
#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <variant>

#include "dcfs/fuse_wire.h"

extern "C" {
void crucible_assume(uint8_t x, const char *file, int line);
void crucible_assert(uint8_t x, const char *file, int line);
void crucible_havoc_memory(void *p, size_t len);
}
#define assuming(e) crucible_assume(e, __FILE__, __LINE__)
#define check(e) crucible_assert(e, __FILE__, __LINE__)

namespace {
constexpr size_t kHeader = sizeof(fuse_in_header);
constexpr size_t kMax = kHeader + 8;
}  // namespace

int main() {
  for (size_t n = N_LO; n <= N_HI; ++n) {
    char message[kMax];
    crucible_havoc_memory(message, kMax);
    fuse_in_header header;
    std::memcpy(&header, message, sizeof(header));
    assuming(header.opcode == FUSE_LOOKUP);
    if (n >= kHeader) {
      assuming(header.len == n);
      assuming(header.total_extlen == 0);
    }
    auto decoded = dcfs::DecodeDeviceMessage(std::span<const char>(message, n),
                                             dcfs::SessionState::kInitialized);
    size_t nul = n;  // the offset of the first NUL after the header, or n
    for (size_t i = kHeader; i < n; ++i) {
      if (message[i] == '\0') {
        nul = i;
        break;
      }
    }
    bool expect = n > kHeader && nul == n - 1;
    check(decoded.ok() == expect);
    if (decoded.ok()) {
      const auto *lookup = std::get_if<dcfs::LookupRequest>(&decoded->body);
      check(lookup != nullptr);
      check(lookup->name.size() == nul - kHeader);
      check(lookup->name.data() == message + kHeader);
    }
  }
  return 0;
}
