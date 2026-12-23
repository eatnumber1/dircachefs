// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_COST_CPU_STAT_H_
#define TEST_QEMU_COST_CPU_STAT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The CPU time of a cgroup in microseconds, from its cpu.stat.
struct CpuStat {
  uint64_t usage_usec = 0;
  // Absent where the file has no such line (a kernel without them).
  std::optional<uint64_t> user_usec = std::nullopt;
  std::optional<uint64_t> system_usec = std::nullopt;
};

// The usage_usec, user_usec and system_usec lines of the cpu.stat `text`; an
// error when usage_usec is missing or no number; a half of the split that
// is no number is absent.
absl::StatusOr<CpuStat> ParseCpuStat(std::string_view text);

// The COST-CPU line, without its newline: the split of the daemon's CPU time
// between user and system code. Empty where either half is unknown. It is a
// report; the COST line carries the usage and nothing reads this one.
std::string CostCpuLine(const CpuStat &stat);

}  // namespace dcfs

#endif  // TEST_QEMU_COST_CPU_STAT_H_
