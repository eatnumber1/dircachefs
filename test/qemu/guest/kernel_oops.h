// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_KERNEL_OOPS_H_
#define TEST_QEMU_GUEST_KERNEL_OOPS_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// How many lines dump_stack's header (CPU, Hardware name, Workqueue, ...) may
// take between warn_alloc's header and its trace, and how many advisory lines
// a report holds.
constexpr std::size_t kMaxLinesBeforeTrace = 12;
constexpr std::size_t kMaxAdvisoryLines = 100;

// The lines the guest prints for the kernel's own failures in `kernel_log`
// (one message per line): `KERNEL-OOPS: <line>` for each of the first 20
// lines with an oops, BUG, WARNING, call trace or panic in it (the host's
// verdict fails a boot that prints one; hardware advisories "SRSO: WARNING:
// See ..." are not, nor the traces of a dump of the tasks, state_dump.h), then
// `KERNEL-LOG: <line>` for the log from 20 lines
// before the first match to 40 after it. A warn_alloc "page allocation
// failure" block (no __GFP_NOFAIL), through its trace, is no failure (its
// caller copes): it prints last as `KERNEL-ADVISORY:<line>`, with no timestamp
// or space, which the host's pattern would read as a trace.
std::vector<std::string> KernelOopsReport(std::string_view kernel_log);

// `kernel_log` as dmesg(1) prints it: syslog(2)'s READ_ALL leaves each
// message's "<level>" prefix on, and dmesg takes it off.
std::string StripLogLevels(std::string_view kernel_log);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_OOPS_H_
