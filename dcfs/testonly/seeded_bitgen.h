// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SEEDED_BITGEN_H_
#define DCFS_TESTONLY_SEEDED_BITGEN_H_

#include <random>

#include "absl/random/random.h"

namespace dcfs {

// A BitGen with a fixed seed, for every test that needs one (Context::rng
// wants a generator): the numbers are the same in every run, so what a test
// does with them is reproducible. A BitGen made without a seed draws one from
// the system; repo_shape's unseeded_random refuses that.
inline constexpr unsigned kTestSeedFirst = 4;
inline constexpr unsigned kTestSeedSecond = 10;

inline absl::BitGen SeededBitGen() {
  return absl::BitGen(std::seed_seq{kTestSeedFirst, kTestSeedSecond});
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SEEDED_BITGEN_H_
