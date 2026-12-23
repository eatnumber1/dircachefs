// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_QEMU_THREADS_H_
#define TEST_QEMU_QEMU_THREADS_H_

// What the host says of QEMU's threads at a guest's limit (F4012): did the
// vCPU thread ("CPU 0/TCG", "CPU 0/KVM") sleep, wait for a CPU or run? Its
// state, utime and stime and schedstat (run time, run-queue wait, slices)
// say. pressure_probe --sysrq-at reads every thread at the limit and after the
// dump, and prints both with the host's wall time since the command started
// and the guest's last "[ SSS.UUU]" log stamp (the dump's own lines make the
// second the guest's uptime). A file not read leaves its fields "?".
#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// What begins each line this prints into the log.
inline constexpr std::string_view kThreadsPrefix = "QEMU-THREADS";

// One thread of the process as read once.
struct QemuThread {
  pid_t tid = 0;
  std::string comm = {};
  char state = '?';
  std::optional<int64_t> utime_ticks = std::nullopt;
  std::optional<int64_t> stime_ticks = std::nullopt;
  // /proc/PID/task/TID/schedstat, in ns, ns and slices.
  std::optional<int64_t> run_ns = std::nullopt;
  std::optional<int64_t> wait_ns = std::nullopt;
  std::optional<int64_t> slices = std::nullopt;
};

// Whether a thread of this name is a vCPU of QEMU: "CPU <n>/TCG" or
// "CPU <n>/KVM" (QEMU names it so; the accelerator is after the slash).
bool IsVcpuThread(std::string_view comm);

// The threads of `pid` under `proc` (/proc, or a tree like it), by tid; an
// error if the task directory cannot be listed (the process has gone).
absl::StatusOr<std::vector<QemuThread>> ReadQemuThreads(std::string_view proc,
                                                        pid_t pid);

// `line` without the kernel stamp ("[   48.738462] ") it begins with, if any
// (the guest runs with printk.time=1, so every line of its dump has one).
std::string_view WithoutKernelStamp(std::string_view line);

// The seconds of the last line of `log` that begins with a kernel stamp
// "[ 12.345678]" (after the "^_" echoes the console may put first); nullopt
// if no line has one.
std::optional<double> LastGuestStamp(std::string_view log);

// The lines for sample number `sample` (1 or 2): a header with the host's
// wall time since the command started and the guest's stamp, then a line per
// thread, vCPU ones marked vcpu=yes. With `earlier` (the first sample) each
// line has what its CPU ticks (d_cpu_ticks) and, if schedstat was read, its
// run time and wait grew by (d_run_ns, d_wait_ns).
std::vector<std::string> QemuThreadLines(
    int sample, absl::Duration host_wall, std::optional<double> guest_stamp,
    const std::vector<QemuThread> &threads,
    const std::vector<QemuThread> *earlier);

}  // namespace dcfs

#endif  // TEST_QEMU_QEMU_THREADS_H_
