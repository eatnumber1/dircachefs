// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_COST_ATTRIBUTION_H_
#define TEST_QEMU_COST_ATTRIBUTION_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs::cost {

using Layout = absl::flat_hash_map<std::string, uint32_t>;

// Member byte offsets and enum values from the running kernel's BTF v1.
absl::StatusOr<Layout> ReadLayout(std::string_view btf);

struct Attribution {
  uint64_t raw_bytes = 0;
  uint64_t excluded_bytes = 0;
  // Per-file sums: device, inode, generation, exclusion class, bytes.
  // Shared filesystem metadata remains in raw_bytes, never excluded.
  std::string ledger;
};

// Regression-test check only: proves its ring overran. Not an accounting input.
absl::Status CheckTraceStats(std::string_view stats);
// Fail closed: a partial attribution must never reduce a budget counter.
absl::Status CheckProbeProfile(std::string_view profile);
absl::Status ReconcileWrites(const Attribution &result, uint64_t counted);

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger);
absl::Status CheckAggregationErrors(uint64_t errors);

}  // namespace dcfs::cost
#endif  // TEST_QEMU_COST_ATTRIBUTION_H_
