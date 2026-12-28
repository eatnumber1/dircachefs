// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sip_hash.h"

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/algorithm/container.h"
#include "gtest/gtest.h"
#include "vectors.h"

namespace dcfs {
namespace {

constexpr size_t kVectors = 64;

// Upstream's vectors: the hash of the first n of the bytes 0, 1, 2... under
// the key 0..15. They show that the right function is linked, with the right
// rounds and output length.
//
// No proof replaces them: it would compare the function with a second statement
// of it, and only these vectors could tell that the statement is SipHash.
TEST(SipHashTest, AgreesWithThePublishedVectors) {
  SipHashKey key = {};
  absl::c_iota(key, uint8_t{0});
  std::array<uint8_t, kVectors> in = {};
  absl::c_iota(in, uint8_t{0});
  for (size_t size = 0; size < in.size(); ++size) {
    std::span<const uint8_t> expected = std::span(vectors_sip64)[size];
    uint64_t hash = SipHash(key, std::span(in).first(size));
    for (size_t i = 0; i < sizeof(hash); ++i) {
      EXPECT_EQ(static_cast<uint8_t>(hash >> (CHAR_BIT * i)), expected[i])
          << size << " bytes in, byte " << i;
    }
  }
}

}  // namespace
}  // namespace dcfs
