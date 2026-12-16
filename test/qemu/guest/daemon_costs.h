// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a dcfs daemon under test did, by its counters file
// (dcfs/testonly/cost_counter.h): the requests it answered and its calls on
// the backing filesystem, read with no timer.
#ifndef TEST_QEMU_GUEST_DAEMON_COSTS_H_
#define TEST_QEMU_GUEST_DAEMON_COSTS_H_

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The counters file of the next daemon this process starts: set in the
// environment the daemon inherits (DCFS_COUNTERS_FILE).
absl::Status CountInto(const std::string &counters);

// A running daemon's counters file and its dcfs mount.
struct DaemonCounters {
  std::string counters;
  std::string mount;
};

// What the daemon did, by counter: "request.<OP>" (but the barrier's
// STATFS) and kBackingCalls, its calls on the backing filesystem.
using Costs = std::map<std::string, uint64_t, std::less<>>;
inline constexpr std::string_view kBackingCalls = "backing_calls";

// The costs of `fn`, those that are not zero. The barrier's STATFS ends each
// reading, and its own backing calls land in the reading after `fn`: a
// third reading, of the barrier alone, measures them, and they are taken off.
absl::StatusOr<Costs> CostsOf(const DaemonCounters &daemon,
                              absl::FunctionRef<absl::Status()> fn);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_COSTS_H_
