// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_STATE_DUMP_H_
#define TEST_QEMU_STATE_DUMP_H_

#include <string_view>
#include <vector>

namespace dcfs {

// The first line of the kernel's dump of its tasks (sysrq-t), and the line
// after the last task (kernel/workqueue.c:show_all_workqueues, Linux 6.12.122,
// 6.18.68 and 7.3.9).
inline constexpr std::string_view kStateDumpBegin = "sysrq: Show State";
inline constexpr std::string_view kStateDumpEnd =
    "Showing busy workqueues and worker pools:";

// Which of `lines`, a kernel log's or a console's, are the "Call Trace:" lines
// such a dump prints itself, which are no failure of the kernel: between a
// begin and its end, the first one after each "task:" line (for a task with no
// trace of its own, that of a stall the dump itself caused). Any other line is
// not marked: a second trace after a task, a BUG or a WARNING inside the dump,
// a trace outside it, and all of a dump that has no end. A line may begin with
// the console's echoes ("^_") and the kernel's stamp, and end with a CR.
std::vector<bool> StateDumpTraces(const std::vector<std::string_view> &lines);

}  // namespace dcfs

#endif  // TEST_QEMU_STATE_DUMP_H_
