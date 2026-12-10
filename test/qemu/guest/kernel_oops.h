// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_KERNEL_OOPS_H_
#define TEST_QEMU_GUEST_KERNEL_OOPS_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs::testonly {

// The lines the guest prints for the kernel's own failures in `kernel_log`
// (one message per line): `KERNEL-OOPS: <line>` for each of the first 20
// lines with an oops, BUG, WARNING, call trace or panic in it (the host's
// verdict fails a boot that prints one; the hardware advisories "SRSO:
// WARNING: See ..." are not failures), then, if any matched, `KERNEL-LOG:
// <line>` for the log from 20 lines before the first match to 40 after it,
// clamped to the log. No match, no lines. The lines carry no newline.
std::vector<std::string> KernelOopsReport(std::string_view kernel_log);

// `kernel_log` as dmesg(1) prints it: syslog(2)'s READ_ALL leaves each
// message's "<level>" prefix on, and dmesg takes it off.
std::string StripLogLevels(std::string_view kernel_log);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_KERNEL_OOPS_H_
