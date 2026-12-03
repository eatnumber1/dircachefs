// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_COST_ATTRIBUTION_H_
#define TEST_QEMU_COST_ATTRIBUTION_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"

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

// Empty identity is the residual raw I/O without a regular-file attribution.
void AddReadBio(Attribution &result, std::string_view file, uint64_t bytes,
                uint64_t count);

// The syscall (VFS) meter's totals: the read and write calls a cgroup's
// processes issued and the bytes those calls returned, not asked for.
struct VfsCounts {
  uint64_t reads = 0;
  uint64_t read_bytes = 0;
  uint64_t writes = 0;
  uint64_t write_bytes = 0;
};

// Fail closed: a partial attribution must never reduce a budget counter.
absl::Status CheckProbeProfile(std::string_view profile);
absl::Status ReconcileWrites(const Attribution &result, uint64_t counted);

// Documentation/admin-guide/iostats.rst: completed plus merged requests,
// sectors and flushes, never elapsed times or discards.
using DiskCounts = std::array<uint64_t, 5>;

// The "COST ..." line of cost_report's report: `usage` microseconds of CPU,
// the disks' counters since the baseline, the daemon's cgroup io.stat sums
// (reads, writes and bytes) less `excluded` write bytes, and the VFS meter's
// syscall counts and returned bytes. An absent meter (attribution off) prints
// `?` for its four keys, not 0, so a missing meter does not read as a measured
// "no I/O".
std::string FormatCostLine(uint64_t usage, const DiskCounts &counts,
                           const absl::flat_hash_map<std::string, uint64_t> &io,
                           uint64_t excluded,
                           absl::optional_ref<const VfsCounts> vfs);

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger);
absl::StatusOr<VfsCounts> ReadVfsCounts(std::string_view vfs);
absl::Status CheckAggregationErrors(uint64_t errors);

}  // namespace dcfs::cost
#endif  // TEST_QEMU_COST_ATTRIBUTION_H_
