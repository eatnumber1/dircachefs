// EXPERIMENT (parser-proof-third-party): crux-llvm harness, GETATTR.
// For each length n from 0 to kMax (a concrete loop: crux-llvm cannot format a
// symbolic number in the refusal's message, measured) every byte of the
// message is symbolic. The header's len is assumed to be n and its
// total_extlen 0 (the two refusals by those are the other harness's); the
// decoder's verdict, flag and handle are checked against the table's row
// `in=16[...]` and the struct's fields.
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
constexpr size_t kArgs = 16;  // sizeof(fuse_getattr_in)
constexpr size_t kMax = kHeader + kArgs + 8;
#ifndef N_LO
#define N_LO 0
#define N_HI kMax
#endif
}  // namespace

int main() {
  for (size_t n = N_LO; n <= N_HI; ++n) {
    char message[kMax];
    crucible_havoc_memory(message, kMax);
    fuse_in_header header;
    std::memcpy(&header, message, sizeof(header));
    assuming(header.opcode == FUSE_GETATTR);
    if (n >= kHeader) {
      assuming(header.len == n);
      assuming(header.total_extlen == 0);
    }
    auto decoded = dcfs::DecodeDeviceMessage(std::span<const char>(message, n),
                                             dcfs::SessionState::kInitialized);
    bool expect = n >= kHeader + kArgs;
    check(decoded.ok() == expect);
    if (decoded.ok()) {
      const auto *getattr = std::get_if<dcfs::GetattrRequest>(&decoded->body);
      check(getattr != nullptr);
      uint32_t flags;
      std::memcpy(&flags, message + kHeader, sizeof(flags));
      check(getattr->fh.has_value() == ((flags & FUSE_GETATTR_FH) != 0));
      if (getattr->fh.has_value()) {
        uint64_t fh;
        std::memcpy(&fh, message + kHeader + 8, sizeof(fh));
        check(*getattr->fh == fh);
      }
    }
  }
  return 0;
}
