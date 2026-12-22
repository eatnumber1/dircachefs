// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which block devices the guest's drop of caches flushes (guest.h,
// FlushBlockDeviceBuffers), and whether it flushes at all.
#ifndef TEST_QEMU_GUEST_FLUSH_DEVICES_H_
#define TEST_QEMU_GUEST_FLUSH_DEVICES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"

namespace dcfs {

// Whether the kernel was built with SMP, from `version`, the text of
// /proc/sys/kernel/version: init/Makefile puts " SMP " in UTS_VERSION when
// CONFIG_SMP is set (smp-flag-$(CONFIG_SMP), then
// `utsver=... "#build-version" $(smp-flag-y) $(preempt-flag-y) timestamp`;
// Linux v6.12.122, v6.18.68, v7.3.9). Where it is not,
// mm/swap.c:lru_add_drain_all only calls lru_add_drain and never
// lru_add_and_bh_lrus_drain, which empties the buffer-head LRU; with SMP it
// queues lru_add_drain_per_cpu, which does (in mm/folio.c on v7.3.9). So only a
// kernel without SMP (our UML time-travel builds) needs its devices flushed. A
// version with no SMP word, an empty one included, counts as a kernel without.
bool KernelIsSmp(std::string_view version);

// The device nodes (the mount sources) of the filesystems in `mountinfo`
// (/proc/self/mountinfo) that sit on a block device, each once, in the order
// of the file, without the devices `is_device_mapper` accepts for their
// major:minor. A device-mapper device is left alone: BLKFLSBUF writes its
// dirty buffers out, which on a table that fails I/O makes the drop fail
// where the test did not mean the failure to appear, and on a suspended
// device it waits.
std::vector<std::string> DevicesToFlush(
    std::string_view mountinfo,
    absl::FunctionRef<bool(std::string_view)> is_device_mapper);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FLUSH_DEVICES_H_
