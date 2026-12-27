// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A backing filesystem on a slow disk: a device-mapper target that delays
// every read and write. A guest that uses it has //bench:dcfs_bench in its data
// and `dm_delay` in its modules.
#ifndef TEST_QEMU_GUEST_SLOW_BACKING_H_
#define TEST_QEMU_GUEST_SLOW_BACKING_H_

#include <cstdint>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Makes the directory `mountpoint` and mounts the ext4 of `device` there,
// behind a target that delays each read and write by `delay_ms`. `fill` runs
// first, with the filesystem mounted there at the disk's own speed. A guest has
// one.
absl::Status MountSlow(std::string_view device, std::string_view mountpoint,
                       int delay_ms, absl::FunctionRef<absl::Status()> fill);
absl::Status UnmountSlow(std::string_view mountpoint);

// The reads that the target has completed. Each takes the delay, so they say
// how far an operation got, whatever the clock or the load.
absl::StatusOr<uint64_t> SlowReads();

// Makes the benchmarks' tree in `directory`: `entries` files in t/000/00 and
// so on, a hundred in each, and `big` files in big/ (bench/tree.h).
absl::Status MakeBenchmarkTree(std::string_view directory, int entries,
                               int big);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SLOW_BACKING_H_
