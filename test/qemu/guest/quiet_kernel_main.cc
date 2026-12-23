// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// /bin/quiet_kernel: guest/init runs it in a quiet guest (not under
// dcfs_noisy=1) before any test: the sysctls that take the kernel's
// spontaneous writeback and reclaim away (guest/quiet_kernel.sh reads them
// back), and on a kernel older than 6.18 every disk's share of the writeback
// threshold (guest.h, ReserveDiskWriteback). Says what it could not set, as
// init did; a failure changes no verdict by itself.
#include <iostream>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "test/qemu/guest/guest.h"

int main() {
  // The flusher threads' periodic wakeup off: a dirty page stays dirty until
  // `sync`, fsync, syncfs, fsfreeze or unmount writes it. Nothing expires
  // within a test: a day, as a larger value overflows the kernel's unsigned
  // centisecond-to-millisecond product. Laptop mode off, and the cache
  // pressure at its default, not lowered: drop_caches reaches dentries and
  // inodes through the same slab shrinkers, whose object counts it scales,
  // and at 1 `echo 3 >drop_caches` dropped 2 of 1091 unused dentries.
  constexpr std::pair<std::string_view, std::string_view> kSysctls[] = {
      {"dirty_writeback_centisecs", "0"},
      {"dirty_expire_centisecs", "8640000"},
      {"laptop_mode", "0"},
      {"vfs_cache_pressure", "100"},
  };
  for (const auto &[name, value] : kSysctls) {
    absl::Status status =
        dcfs::WriteFile(std::string("/proc/sys/vm/").append(name), value);
    if (!status.ok()) {
      std::cout << "init: could not set vm." << name << " to " << value << ": "
                << status << "\n";
    }
  }
  absl::Status shares = dcfs::ReserveDiskWriteback();
  if (!shares.ok()) {
    std::cout << "init: could not give the disks their share of the "
                 "writeback threshold: "
              << shares << "\n";
  }
  return 0;
}
