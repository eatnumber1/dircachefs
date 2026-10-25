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
  // One record per charged bio: device, inode (or -), hex basename, bytes.
  // Shared filesystem metadata is deliberately left unattributed.
  std::string ledger;
};

absl::StatusOr<Attribution> AttributeWrites(std::string_view trace,
                                            std::string_view devices,
                                            uint64_t cgroup_id,
                                            const Layout &layout);

// Fail closed: a partial attribution must never reduce a budget counter.
absl::Status CheckTraceStats(std::string_view stats);
absl::Status CheckProbeProfile(std::string_view profile);
absl::Status ReconcileWrites(const Attribution &result, uint64_t counted);

}  // namespace dcfs::cost
#endif  // TEST_QEMU_COST_ATTRIBUTION_H_
