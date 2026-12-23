// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_HOST_PROCS_H_
#define TEST_QEMU_UML_HOST_PROCS_H_

// What the host says of the processes of a hung UML guest, which the kernel's
// sysrq dump cannot: whether its userspace spins. In UML (SKAS) each guest
// address space is a host process, a descendant of the UML kernel's. One
// snapshot is taken at the limit, of what is exact without an interval: the
// state, the syscall, the wchan, and the CPU used over the process's whole
// life against its age (its share). A spinner shows a share near 1.0, a
// starved process little CPU while runnable. Each read is one bounded read; a
// failed one is noted on that process's line, never fatal, never retried.
// What it cannot see: without CONFIG_PROC_CHILDREN, or with a /proc of another
// pid namespace, only the root's line appears, with `children:` in its notes.
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The most processes a snapshot holds: a guest's processes are descendants
// too, and a runaway fork must not make the dump long.
inline constexpr std::size_t kMaxHostProcs = 256;

// The most bytes read of one /proc file.
inline constexpr std::size_t kHostProcReadBytes = 16384;

// The unit of stat's times: USER_HZ, 100 on x86_64 and arm64 (the kernel's
// asm-generic/param.h), whatever CONFIG_HZ is.
inline constexpr int64_t kClockTicksPerSecond = 100;

// The fields of /proc/PID/stat this reads: the name between the parentheses
// (it may hold spaces and parentheses itself), the state letter, utime+stime
// (fields 14 and 15) of the whole thread group, and the start time (22), all
// in clock ticks.
struct HostProcStat {
  std::string comm;
  char state = '?';
  int64_t cpu_ticks = 0;
  int64_t start_ticks = 0;
  // Fields 10 and 12: this process's page faults, not its children's.
  int64_t min_faults = 0;
  int64_t maj_faults = 0;
};

// nullopt for text that is not a stat line.
std::optional<HostProcStat> ParseHostProcStat(std::string_view stat);

// One process as read once. A field that could not be read is "" (or nullopt)
// and the reason is in `notes`, as "syscall: PERMISSION_DENIED".
struct HostProcSample {
  pid_t pid = 0;
  std::string comm = {};
  char state = '?';
  std::optional<int64_t> cpu_ticks = std::nullopt;
  std::optional<int64_t> start_ticks = std::nullopt;
  std::optional<int64_t> min_faults = std::nullopt;
  std::optional<int64_t> maj_faults = std::nullopt;
  // /proc/PID/syscall without its newline: "running", "-1 SP PC" (not in a
  // syscall) or "NR ARGS... SP PC".
  std::string syscall = {};
  // /proc/PID/wchan: the kernel function it sleeps in, or "0".
  std::string wchan = {};
  std::vector<std::string> notes = {};
};

struct HostProcSnapshot {
  std::vector<HostProcSample> procs;
  // More than kMaxHostProcs processes were found; the rest are not here.
  bool truncated = false;
  // How long the root has lived, in seconds, as the caller measured it: the
  // age of the others follows from their start times. (/proc/uptime is not
  // that clock on every host: a VM's can be hours off the start times.)
  std::optional<double> root_age_seconds;
};

// `root` and all its descendants under `proc` (/proc, or a tree like it), found
// through the children files of their tasks, each read once. `root_age_seconds`
// is how long the root has been running, which the caller knows from its own
// clock (it started the root); nullopt if it does not.
HostProcSnapshot TakeHostProcSnapshot(std::string_view proc, pid_t root,
                                      std::optional<double> root_age_seconds);

// One line per process, then one if truncated:
//   UML-HOST-PROC pid=108 comm=x state=R syscall=running wchan=0 rip=-
//       min_flt=9 maj_flt=0 cpu_s=230.40 age_s=232.10 share=0.99
// min_flt and maj_flt are the process's page faults over its life (a fault
// loop shows far above the others' beside a high share). cpu_s is utime+stime
// of the thread group (the exited threads' too), age_s the root's age less the
// start time's distance from the root's (the first line's), share their
// quotient; "?" for what is unknown. rip is the pc of the syscall line. A
// failed read ends the line as `notes=[...]`.
std::vector<std::string> HostProcLines(const HostProcSnapshot &snapshot);

// The line of the runner's header about the host's CPU: the first `model name`
// of `cpuinfo` (x86's /proc/cpuinfo; "unknown" where there is none, as on
// arm64) and, when the host says it, the bytes of FPU state it saves
// (`xsave_bytes`, CPUID leaf 0xD). Never fails: the guest's memory follows the
// host's CPU in ways not yet all known, so a red run names the CPU it ran on.
std::string HostCpuLine(std::string_view cpuinfo,
                        std::optional<uint32_t> xsave_bytes);

}  // namespace dcfs

#endif  // TEST_QEMU_UML_HOST_PROCS_H_
