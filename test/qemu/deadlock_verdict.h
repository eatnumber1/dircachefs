// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_DEADLOCK_VERDICT_H_
#define TEST_QEMU_DEADLOCK_VERDICT_H_

// What the runners make of the console lines of the guest's deadlock
// detector (guest/deadlock.h, written by guest/mem_sampler_main.cc): the
// verdict text of run-qemu.sh (pressure_probe --verdict) and of uml_runner
// (uml_verdict), the same words for both, and the cut of the kernel's dump of
// the tasks out of the log (sysrq_dump.h).
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The first line the guest prints when every task of the test waits with no
// timeout and nothing is in flight; then one kDeadlockTaskPrefix line per
// task, then kTestFailedLine, then the kernel's dump of the tasks (or their
// stacks).
inline constexpr std::string_view kDeadlockHeader =
    "DCFS-DEADLOCK: every task of the test waits with no timeout and nothing "
    "is in flight";
inline constexpr std::string_view kDeadlockTaskPrefix = "DCFS-DEADLOCK-TASK ";
inline constexpr std::string_view kTestFailedLine = "TEST-FAILED";

// The tasks the guest named: "pid=72 name=sh waits=rt_sigsuspend" each.
struct DeadlockedTask {
  std::string pid;
  std::string name;
  std::string wait;
};

// The task of one task line ("DCFS-DEADLOCK-TASK pid=72 name=sh waits=pause"),
// or nullopt for a line that is not one.
std::optional<DeadlockedTask> ParseDeadlockTask(std::string_view line);

// What the guest said of its deadlock in `log` (the first header and the task
// lines that follow it), or nullopt if it said none.
std::optional<std::vector<DeadlockedTask>> DeadlockInLog(std::string_view log);

// The words of a verdict for a deadlock of `tasks`. A self-sufficient message:
// what the state means, which tasks, and what a test that waits on purpose
// does instead.
std::string DeadlockVerdictText(const std::vector<DeadlockedTask> &tasks);

// How many bytes of `log` end the part that is the test's: through the line
// after the task lines that is kTestFailedLine, or nullopt if `log` has no
// deadlock (or no such line). What follows is the dump.
std::optional<size_t> DeadlockKeepBytes(std::string_view log);

}  // namespace dcfs

#endif  // TEST_QEMU_DEADLOCK_VERDICT_H_
