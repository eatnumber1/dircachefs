// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_MEM_SAMPLER_H_
#define TEST_QEMU_GUEST_MEM_SAMPLER_H_

#include <cstdint>
#include <set>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"

namespace dcfs::testonly {

// The extremes of a guest's memory over the samples taken so far, in KiB
// (guest/init, "Guest memory sampler", names each field of the MEM line).
struct MemPeaks {
  int64_t total = 0;
  int64_t min_avail = -1;
  int64_t peak_used = 0;
  int64_t peak_cached = 0;
  int64_t peak_anon = 0;
  int64_t peak_shmem = 0;
  int64_t peak_ramdisks = 0;
  int64_t peak_shmem_other = 0;
  int64_t peak_slab = 0;
  int64_t dcfs_hwm = 0;
  int64_t top_hwm = 0;
  std::string top_name;  // name:pid of the process with top_hwm
  int64_t samples = 0;
  std::string up;  // the uptime at the last sample, as /proc/uptime has it
  // The pids whose status had no VmHWM at the last full scan and that were
  // no zombie (which has none either, and whose pid a process may take
  // next): kernel threads, most of a guest's processes, which nine samples
  // in ten leave unread.
  std::set<std::string> kernel_threads;
};

// Takes one sample into `peaks`: `proc`/meminfo, `proc`/uptime and the status
// of every process under `proc`, with `ramdisks_kib` in use on the RAM disks'
// tmpfs. A file that cannot be read (a process that exited meanwhile) is
// skipped: the sampler never stops for one. Reading a status file is what a
// sample costs (2026-12-12: half an emulated guest's CPU at ten samples a
// second), so only every tenth sample reads the kernel threads' again, which
// is when a pid one of them left to a process is noticed.
void Sample(std::string_view proc, int64_t ramdisks_kib,
            MemPeaks *absl_nonnull peaks);

// The MEM line of `peaks`, with its newline.
std::string MemLine(const MemPeaks &peaks);

// KiB in use on the file system mounted at `ramdisks` (the tmpfs of a guest's
// RAM disks), or 0 where it is no mount of its own: not there, or on the
// file system `root` is on.
int64_t RamdisksKib(std::string_view root, std::string_view ramdisks);

// Puts `line` at `out` as a new file: written beside it and renamed over it,
// so a reader opens the line before or this one and never an empty file,
// which a rewrite in place leaves between its truncate and its write.
void Publish(std::string_view out, std::string_view line);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_MEM_SAMPLER_H_
