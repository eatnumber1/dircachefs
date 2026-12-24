// EXPERIMENT (parser-proof-third-party): crux-llvm harness, BATCH_FORGET.
// For each n from N_LO to N_HI every byte is symbolic (len is assumed n,
// total_extlen 0, opcode BATCH_FORGET). The row: a struct of 8 bytes whose
// count says how many 16-byte forgets follow, and nothing else.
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
constexpr size_t kStruct = sizeof(fuse_batch_forget_in);
constexpr size_t kOne = sizeof(fuse_forget_one);
constexpr size_t kMax = kHeader + kStruct + 2 * kOne;
}  // namespace

int main() {
  for (size_t n = N_LO; n <= N_HI; ++n) {
    char message[kMax];
    crucible_havoc_memory(message, kMax);
    fuse_in_header header;
    std::memcpy(&header, message, sizeof(header));
    assuming(header.opcode == FUSE_BATCH_FORGET);
    if (n >= kHeader) {
      assuming(header.len == n);
      assuming(header.total_extlen == 0);
    }
    auto decoded = dcfs::DecodeDeviceMessage(std::span<const char>(message, n),
                                             dcfs::SessionState::kInitialized);
    uint32_t count = 0;
    std::memcpy(&count, message + kHeader, sizeof(count));
    bool expect = n >= kHeader + kStruct &&
                  n - kHeader - kStruct == static_cast<size_t>(count) * kOne;
    check(decoded.ok() == expect);
    if (decoded.ok()) {
      const auto *batch =
          std::get_if<dcfs::BatchForgetRequest>(&decoded->body);
      check(batch != nullptr);
      check(batch->forgets.size() == count);
      for (size_t i = 0; i < count; ++i) {
        uint64_t nodeid;
        uint64_t nlookup;
        std::memcpy(&nodeid, message + kHeader + kStruct + i * kOne, 8);
        std::memcpy(&nlookup, message + kHeader + kStruct + i * kOne + 8, 8);
        check(batch->forgets[i].nodeid == nodeid);
        check(batch->forgets[i].nlookup == nlookup);
      }
    }
  }
  return 0;
}
