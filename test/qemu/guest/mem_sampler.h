// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_MEM_SAMPLER_H_
#define TEST_QEMU_GUEST_MEM_SAMPLER_H_

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/time/time.h"

namespace dcfs {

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
  // The pids the kernel marked as kernel threads (Kthread: 1 in their
  // status) at the last full scan: most of a guest's processes, which nine
  // samples in ten leave unread. A process with no VmHWM that is not marked
  // (exiting, or a zombie) is not among them: its pid may go to a process
  // next.
  absl::btree_set<std::string> kernel_threads;
  // The dcfs daemons found so far, by pid, with the start time (field 22 of
  // the process's stat) it had: a daemon is found by its /dev/fuse descriptor
  // but counted to its end, since it closes the descriptor before it shuts
  // down (dcfs/main.cc AbortConnection) and a pid may go to another process.
  absl::btree_map<std::string, std::string> daemons;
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

// The flags of the sampler program (guest/mem_sampler_main.cc) before OUT, in
// the order --announce, --slow, each at most once, and what they mean: with
// --slow the time between two samples is a second, not a tenth of one, for a
// guest whose clock jumps when it idles (UML with time travel), which a
// faster sampler would keep ticking. `count` is how many there were.
struct SamplerFlags {
  bool announce = false;
  bool slow = false;  // --slow
  absl::Duration period;
  size_t count = 0;
};
SamplerFlags ParseFlags(const std::vector<std::string_view> &args);

// Whether the process `pid` has a descriptor open on a fusectl mount, as the
// sampler's own detached mount is (guest/deadlock.h, ReadSnapshot).
bool HoldsFusectl(std::string_view proc, int64_t pid);

// Whether the sampler of a guest whose kernel command line is `cmdline`
// mounts fusectl at its start: it does, unless the guest declares
// dcfs_no_sampler_fusectl=1 (qemu_cc_test's no_sampler_fusectl, for a test
// that needs no other holder of fusectl's one superblock).
bool SamplerMountsFusectl(std::string_view cmdline);

// The MEM line of `peaks`, with its newline.
std::string MemLine(const MemPeaks &peaks);

// KiB in use on the file system mounted at `ramdisks` (the tmpfs of a guest's
// RAM disks), or 0 where it is no mount of its own: not there, or on the
// file system `root` is on.
int64_t RamdisksKib(std::string_view root, std::string_view ramdisks);

// What a guest has done since it booted, as its kernel counts it: context
// switches and forks (/proc/stat's ctxt and processes) and, by block device,
// the reads and writes completed (/proc/diskstats). A partition is a device
// there beside its disk, and a loop or dm device beside what it sits on, so
// one request can count more than once: the sum says whether the guest did
// I/O, not how much.
struct Activity {
  int64_t switches = 0;
  int64_t forks = 0;
  absl::btree_map<std::string, int64_t> requests;  // by device name
};

// The counts under `proc` now; a file that cannot be read counts nothing.
Activity ReadActivity(std::string_view proc);

// The start time of the process `pid` (field 22 of its stat, clock ticks since
// boot; proc_pid_stat(5)), "" if unreadable: a pid and a start time name one
// process for the whole boot. The fields are counted from the last ')', as
// the command name may hold spaces and parentheses.
std::string StartTime(std::string_view proc, std::string_view pid);

// The ACTIVITY line, with its newline: at `up` (as /proc/uptime has it) what
// the guest did since `before`. A device that went away meanwhile (a loop
// device detached) counts nothing, and one that came counts all it did. A run
// killed at its limit ends with a guest that was working (generic/476 through
// dcfs, emulated, 2026-12-13: an hour of fsstress and still going) or one that
// had stopped, and nothing in its log said which: the sampler prints this once
// a minute. It is a report; no verdict reads it.
std::string ActivityLine(std::string_view up, const Activity &before,
                         const Activity &now);

// The work of the speed yardstick: `iterations` rounds of a 64-bit xorshift
// (Marsaglia's 13, 7, 17 from seed 88172645463325252), their values summed.
// It is fixed so that the CALIBRATION lines of two runs compare: the test
// pins the sum of a known count.
uint64_t CalibrationWork(int64_t iterations);

// The CALIBRATION line, with its newline: how many rounds of the work took how
// many microseconds of the thread's own CPU time.
std::string CalibrationLine(int64_t iterations, int64_t cpu_us);

// Does `iterations` rounds of the work and returns their line; empty where
// the thread's CPU clock cannot be read. Guests run under emulation on
// executors of different speeds, and a log with this line says which it was.
// It is a report; no verdict reads it.
std::string RunCalibration(int64_t iterations);

// What follows the sampler's first line: the announce ("first" on `out`,
// flushed), then the CALIBRATION line of `iterations` rounds on `err`: in that
// order, so nothing that waits for the announce is delayed by the work. False
// if the announce cannot be written out.
bool ReportFirstLine(bool announce, int64_t iterations, std::ostream &out,
                     std::ostream &err);

// Puts `line` at `out` as a new file: written beside it and renamed over it,
// so a reader opens the line before or this one and never an empty file,
// which a rewrite in place leaves between its truncate and its write.
void Publish(std::string_view out, std::string_view line);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_MEM_SAMPLER_H_
