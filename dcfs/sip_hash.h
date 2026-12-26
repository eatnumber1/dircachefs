// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SIP_HASH_H_
#define DCFS_SIP_HASH_H_
// SipHash-2-4 with 64 bits of output (third_party/siphash/README.md): a hash
// that is the same on every machine and in every version of dcfs, for what is
// kept or compared outside the process, and one that nobody can make without
// the key.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dcfs {

inline constexpr size_t kSipHashKeyBytes = 16;
using SipHashKey = std::array<uint8_t, kSipHashKeyBytes>;

uint64_t SipHash(const SipHashKey &key, std::span<const uint8_t> bytes);

}  // namespace dcfs

#endif  // DCFS_SIP_HASH_H_
