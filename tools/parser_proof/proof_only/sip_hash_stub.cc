// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs::SipHash for the proof of what a hidden name is of: it keeps what it is
// given, and answers any number. That the real one is SipHash is
// sip_hash_test's.
#include <cstddef>
#include <cstdint>
#include <span>

#include "bedrock/proof/crucible.h"
#include "dcfs/sip_hash.h"
#include "tools/parser_proof/sip_hash_ghost.h"

namespace dcfs {

Hashed g_hashed = {};

uint64_t SipHash(const SipHashKey &key, std::span<const uint8_t> bytes) {
  ++g_hashed.calls;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kSipHashKeyBytes; ++i) g_hashed.key[i] = key[i];
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < bytes.size(); ++i) g_hashed.bytes[i] = bytes[i];
  g_hashed.size = bytes.size();
  return static_cast<uint64_t>(CrucibleInt64("hash"));
}

}  // namespace dcfs
