// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a guest test prints when it reaches the request its target's power
// cut names (row F1540 b2). A cut boot never reaches guest/init's mem_report,
// which prints the kernel log's out-of-memory and oops lines that the console
// (loglevel=3) hides, so the test prints them here, as mem_report does, and
// then kUmlCutArmedMarker: UmlVerdict::CutFailureReason then sees a failure
// before the cut as it would at the end of any boot.
#ifndef TEST_QEMU_GUEST_CUT_ARM_H_
#define TEST_QEMU_GUEST_CUT_ARM_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"

namespace dcfs {

// guest/init's mem_report pattern of the OOM killer's lines (`grep -i -E`),
// which guest/lib.sh's dmesg_oom_lines repeats: cut_arm_test checks that
// this is init's, and run_qemu_verdict_test that lib.sh's is.
inline constexpr std::string_view kMemOomPattern =
    "out of memory|oom-kill|killed process";

// The lines for `kernel_log` (one message per line, as dmesg prints it):
// its out-of-memory lines as guest/init's mem_report prints them (lines
// with a word of kMemOomPattern in any case, the first 10, each after
// "MEM-OOM: "), then KernelOopsReport's lines, then kUmlCutArmedMarker.
std::vector<std::string> CutArmLines(std::string_view kernel_log);

// Reads the kernel's ring buffer (klogctl's SIZE_BUFFER and READ_ALL, as
// kernel_oops_main.cc does) and prints CutArmLines of it on standard output,
// flushed: a guest test calls it just before the cut's request. The
// kernel's error when the ring buffer cannot be read, and then no marker;
// an internal error when standard output cannot be flushed.
absl::Status ArmCut();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_CUT_ARM_H_
