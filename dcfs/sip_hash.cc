// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sip_hash.h"

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <span>

extern "C" {
#include "siphash.h"
}

namespace dcfs {

uint64_t SipHash(const SipHashKey &key, std::span<const uint8_t> bytes) {
  std::array<uint8_t, sizeof(uint64_t)> out = {};
  // It always returns 0. Its one assert is of the output's length, 8 or 16,
  // which is the constant 8 here, so that it cannot fire.
  siphash(bytes.data(), bytes.size(), key.data(), out.data(), out.size());
  // The lowest byte first, whatever the machine's own order is.
  uint64_t hash = 0;
  for (size_t i = 0; i < out.size(); ++i) {
    hash |= uint64_t{out[i]} << (CHAR_BIT * i);
  }
  return hash;
}

}  // namespace dcfs
