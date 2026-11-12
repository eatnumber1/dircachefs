// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_COST_ATTRIBUTION_H_
#define TEST_QEMU_COST_ATTRIBUTION_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs::cost {

using Layout = absl::flat_hash_map<std::string, uint32_t>;

// Member byte offsets and enum values from the running kernel's BTF v1.
// A module's split BTF uses the running vmlinux BTF as its base.
absl::StatusOr<Layout> ReadLayout(std::string_view btf,
                                  std::string_view base = {});

struct Attribution {
  uint64_t raw_bytes = 0;
  uint64_t excluded_bytes = 0;
  // Per-file sums: device, inode, generation, exclusion class, bytes.
  // Shared filesystem metadata remains in raw_bytes, never excluded.
  std::string ledger;
  struct ReadCounts {
    uint64_t bytes = 0;
    uint64_t count = 0;
  };
  absl::flat_hash_map<std::string, ReadCounts> reads;
};

// Empty identity and metadata never acquire a file attribution.
void AddReadBio(Attribution &result, std::string_view file, uint64_t bytes,
                bool metadata = false, uint64_t count = 1);

// Fail closed: a partial attribution must never reduce a budget counter.
absl::Status CheckProbeProfile(std::string_view profile);
absl::Status ReconcileWrites(const Attribution &result, uint64_t counted);

// Documentation/admin-guide/iostats.rst: completed plus merged requests,
// sectors and flushes, never elapsed times or discards.
using DiskCounts = std::array<uint64_t, 5>;

// The "COST ..." line of cost_report's report: `usage` microseconds of CPU,
// the disks' counters since the baseline, and the daemon's cgroup io.stat sums
// (reads, writes and bytes) less `excluded` write bytes.
std::string FormatCostLine(uint64_t usage, const DiskCounts &counts,
                           const absl::flat_hash_map<std::string, uint64_t> &io,
                           uint64_t excluded);

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger);
absl::Status CheckAggregationErrors(uint64_t errors);

}  // namespace dcfs::cost
#endif  // TEST_QEMU_COST_ATTRIBUTION_H_
