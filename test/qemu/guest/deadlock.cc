// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/deadlock.h"

#include <fcntl.h>
#include <linux/futex.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/guest/mem_sampler.h"

#ifndef __x86_64__
#error "the system call numbers and arguments below are x86-64's"
#endif

namespace dcfs {
namespace {

// PF_KTHREAD, include/linux/sched.h: the flags word of a kernel thread.
constexpr uint64_t kKernelThreadFlag = 0x00200000;
// The first word of a task's init: pid 1.
constexpr int64_t kInitPid = 1;
// The name of the flight recorder's helpers (`flight_recorder stop`, `drain`,
// `flush`, `waitexit` of guest/init and the tests): each waits for the
// recorder's daemon, which waits for the host.
constexpr std::string_view kFlightRecorderName = "flight_recorder";
constexpr size_t kReadChunkBytes = 4096;
constexpr size_t kDirentBytes = 32768;
// /proc/PID/syscall of a task in a system call: the number, six arguments,
// the stack pointer and the program counter.
constexpr size_t kSyscallWords = 1 + kSyscallArgCount + 2;
// The columns of a row of /proc/net/tcp: tx_queue:rx_queue and tr:tm->when.
constexpr size_t kTcpQueueColumn = 4;
constexpr size_t kTcpTimerColumn = 5;
constexpr size_t kTcpMinColumns = 6;
// What ends the `<pointer>` of a /proc/timer_list timer line.
constexpr std::string_view kTimerSeparator = ">, ";
// The words of /proc/PID/stat after the name's parenthesis that the parse
// needs: the state, then ppid, pgrp, session, tty_nr, tpgid, and the flags.
constexpr size_t kStatFlagsWord = 6;
// WNOHANG, include/uapi/linux/wait.h: the option of wait4 and waitid that
// makes them return at once.
constexpr uint32_t kWnohang = 1;
// The argument positions of the timeouts below (the system call's own order).
constexpr size_t kArg2 = 2;
constexpr size_t kArg3 = 3;
constexpr size_t kArg4 = 4;
// The armed timers of /proc/timer_list known never to wake a task of the test;
// any other is doubt (io_uring's timeouts, a perf clock, setitimer, timerfd,
// a later kernel's). Seen in guests of Linux 6.18.68, 6.12.122, 7.3.9 and UML
// 6.18.68: tick_nohz_handler (kernel/time/tick-sched.c) is the tick;
// dl_task_timer (kernel/sched/deadline.c), the deadline server; hrtimer_wakeup
// (kernel/time/hrtimer.c), a sleeper's, judged by its system call; hrtick
// (kernel/sched/core.c), the slice timer, on in 7.3.9 (features.h: HRTICK
// with CONFIG_HRTIMER_REARM_DEFERRED), which only reschedules the running
// task. README.md, "Deadlock detector", says why wheel timers are not asked.
constexpr std::string_view kHousekeepingTimers[] = {
    "tick_nohz_handler", "dl_task_timer", "hrtimer_wakeup", "hrtick"};

absl::StatusOr<std::string> ReadFileStatusAt(DirFd dirfd,
                                             std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = BackingOpenat(dirfd, path, O_RDONLY);
  if (!fd.ok()) return fd.status();
  std::string contents;
  char buf[kReadChunkBytes];
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(*fd, buf, sizeof(buf));
    if (!n.ok()) return n.status();
    if (*n == 0) break;
    contents.append(buf, *n);
  }
  return contents;
}

absl::StatusOr<std::string> ReadFileStatus(std::string_view path) {
  return ReadFileStatusAt(DirFd::kCwd, path);
}

// The text of the file at `path`; "" for one that cannot be read (a fact not
// read is doubt, and an empty file is not any fact the snapshot needs).
std::string ReadFileText(std::string_view path) {
  return ReadFileStatus(path).value_or("");
}

absl::StatusOr<std::vector<std::string>> NameListAt(DirFd dirfd,
                                                    std::string_view path) {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(dirfd, path, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return dir.status();
  std::vector<std::string> names;
  std::vector<char> buf(kDirentBytes);
  while (true) {
    absl::StatusOr<ssize_t> n = BackingGetdents64(*dir, buf.data(), buf.size());
    if (!n.ok()) return n.status();
    if (*n <= 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(*n)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
  return names;
}

absl::StatusOr<std::vector<std::string>> NameList(std::string_view path) {
  return NameListAt(DirFd::kCwd, path);
}

// The names in the directory `path`, or nullopt if it cannot be listed.
std::optional<std::vector<std::string>> Names(std::string_view path) {
  absl::StatusOr<std::vector<std::string>> names = NameList(path);
  return names.ok() ? std::optional<std::vector<std::string>>(*std::move(names))
                    : std::nullopt;
}

bool AllDigits(std::string_view name) {
  return !name.empty() && absl::c_all_of(name, [](char c) {
    return absl::ascii_isdigit(static_cast<unsigned char>(c));
  });
}

std::optional<int64_t> Decimal(std::string_view text) {
  int64_t value = 0;
  if (!absl::SimpleAtoi(text, &value)) return std::nullopt;
  return value;
}

std::optional<uint64_t> Hex(std::string_view text) {
  uint64_t value = 0;
  if (!absl::SimpleHexAtoi(text, &value)) return std::nullopt;
  return value;
}

// The value of the status line `key` ("SigPnd:"), the text after its tabs.
std::optional<std::string_view> StatusValue(std::string_view status,
                                            std::string_view key) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (!absl::StartsWith(line, key)) continue;
    return absl::StripAsciiWhitespace(line.substr(key.size()));
  }
  return std::nullopt;
}

// /proc/PID/syscall: nullopt for a task that is running, not in a system call
// ("-1 sp pc") or whose file is not as described.
std::optional<SyscallFacts> ParseSyscall(std::string_view text) {
  std::vector<std::string_view> words =
      absl::StrSplit(absl::StripAsciiWhitespace(text), ' ', absl::SkipEmpty());
  if (words.size() != kSyscallWords) return std::nullopt;
  SyscallFacts facts;
  std::optional<int64_t> number = Decimal(words[0]);
  if (!number.has_value() || *number < 0) return std::nullopt;
  facts.number = *number;
  for (size_t i = 0; i < kSyscallArgCount; ++i) {
    if (!absl::StartsWith(words[i + 1], "0x")) return std::nullopt;
    std::optional<uint64_t> arg = Hex(words[i + 1].substr(2));
    if (!arg.has_value()) return std::nullopt;
    facts.args[i] = *arg;
  }
  return facts;
}

// The task's stat: name, state and whether it is a kernel thread; nullopt if
// the line is not as proc_pid_stat(5) says.
struct StatLine {
  std::string name;
  char state = '?';
  int64_t ppid = 0;
  bool kernel_thread = false;
};
std::optional<StatLine> ParseStat(std::string_view text) {
  size_t open = text.find('(');
  size_t close = text.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos ||
      close < open) {
    return std::nullopt;
  }
  StatLine line;
  line.name = std::string(text.substr(open + 1, close - open - 1));
  std::vector<std::string_view> rest =
      absl::StrSplit(absl::StripAsciiWhitespace(text.substr(close + 1)), ' ',
                     absl::SkipEmpty());
  if (rest.size() <= kStatFlagsWord || rest[0].size() != 1) return std::nullopt;
  line.state = rest[0][0];
  if (!absl::SimpleAtoi(rest[1], &line.ppid)) return std::nullopt;
  uint64_t flags = 0;
  if (!absl::SimpleAtoi(rest[kStatFlagsWord], &flags)) return std::nullopt;
  line.kernel_thread = (flags & kKernelThreadFlag) != 0;
  return line;
}

// Whether `task` is init or one of the harness's processes, by tgid.
bool IsExcluded(const TaskFacts &task, const std::vector<int64_t> &harness) {
  return task.tgid == kInitPid || absl::c_linear_search(harness, task.tgid);
}

}  // namespace

namespace {

// How a system call's timeout argument says there is none.
enum class Timeout {
  kNegativeInt,   // an int milliseconds: negative waits for ever
  kNullPointer,   // a pointer to a timespec or timeval: null waits for ever
  kWnohangClear,  // the options: no WNOHANG, so the call waits
  kNone,          // the call has no timeout
};

struct WaitRule {
  int64_t number;
  Timeout timeout;
  size_t arg;  // the argument that has the timeout or the options
  std::string_view text;
  bool swaps_signal_mask;
  bool waits_for_child;
};

constexpr std::array<WaitRule, 11> kWaitRules = {{
    {.number = SYS_poll,
     .timeout = Timeout::kNegativeInt,
     .arg = kArg2,
     .text = "poll with timeout -1",
     .swaps_signal_mask = false,
     .waits_for_child = false},
    {.number = SYS_ppoll,
     .timeout = Timeout::kNullPointer,
     .arg = kArg2,
     .text = "ppoll with no timeout",
     .swaps_signal_mask = true,
     .waits_for_child = false},
    {.number = SYS_select,
     .timeout = Timeout::kNullPointer,
     .arg = kArg4,
     .text = "select with no timeout",
     .swaps_signal_mask = false,
     .waits_for_child = false},
    {.number = SYS_pselect6,
     .timeout = Timeout::kNullPointer,
     .arg = kArg4,
     .text = "pselect6 with no timeout",
     .swaps_signal_mask = true,
     .waits_for_child = false},
    {.number = SYS_epoll_wait,
     .timeout = Timeout::kNegativeInt,
     .arg = kArg3,
     .text = "epoll_wait with timeout -1",
     .swaps_signal_mask = false,
     .waits_for_child = false},
    {.number = SYS_epoll_pwait,
     .timeout = Timeout::kNegativeInt,
     .arg = kArg3,
     .text = "epoll_pwait with timeout -1",
     .swaps_signal_mask = true,
     .waits_for_child = false},
    {.number = SYS_epoll_pwait2,
     .timeout = Timeout::kNullPointer,
     .arg = kArg3,
     .text = "epoll_pwait2 with no timeout",
     .swaps_signal_mask = true,
     .waits_for_child = false},
    {.number = SYS_wait4,
     .timeout = Timeout::kWnohangClear,
     .arg = kArg2,
     .text = "wait4",
     .swaps_signal_mask = false,
     .waits_for_child = true},
    {.number = SYS_waitid,
     .timeout = Timeout::kWnohangClear,
     .arg = kArg3,
     .text = "waitid",
     .swaps_signal_mask = false,
     .waits_for_child = true},
    {.number = SYS_pause,
     .timeout = Timeout::kNone,
     .arg = 0,
     .text = "pause",
     .swaps_signal_mask = false,
     .waits_for_child = false},
    {.number = SYS_rt_sigsuspend,
     .timeout = Timeout::kNone,
     .arg = 0,
     .text = "rt_sigsuspend",
     .swaps_signal_mask = true,
     .waits_for_child = false},
}};

// Whether the timeout argument of `rule` says the call waits for ever.
bool WaitsForEver(const WaitRule &rule, const SyscallFacts &sc) {
  uint64_t value = rule.arg < sc.args.size() ? sc.args[rule.arg] : 0;
  switch (rule.timeout) {
    case Timeout::kNegativeInt:
      return static_cast<int32_t>(static_cast<uint32_t>(value)) < 0;
    case Timeout::kNullPointer:
      return value == 0;
    case Timeout::kWnohangClear:
      return (static_cast<uint32_t>(value) & kWnohang) == 0;
    case Timeout::kNone:
      return true;
  }
  return false;
}

// futex(2): WAIT and WAIT_BITSET (private or not, on either clock) with a
// null timeout wait for ever; any other operation or a timeout does not.
std::optional<UntimedWait> FutexWait(const SyscallFacts &sc) {
  constexpr uint32_t kNotCommand = FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME;
  uint32_t command = static_cast<uint32_t>(sc.args[1]) & ~kNotCommand;
  bool waits = command == FUTEX_WAIT || command == FUTEX_WAIT_BITSET;
  if (!waits || sc.args[kArg3] != 0) return std::nullopt;
  return UntimedWait{.text = "futex wait with no timeout"};
}

}  // namespace

std::optional<UntimedWait> ClassifyWait(const SyscallFacts &sc) {
  if (sc.number == SYS_futex) return FutexWait(sc);
  for (const WaitRule &rule : kWaitRules) {
    if (rule.number != sc.number) continue;
    if (!WaitsForEver(rule, sc)) return std::nullopt;
    return UntimedWait{.text = std::string(rule.text),
                       .swaps_signal_mask = rule.swaps_signal_mask,
                       .waits_for_child = rule.waits_for_child};
  }
  return std::nullopt;
}

namespace {

// Why `task` is not in an untimed wait that nothing wakes, or nullopt, with
// its wait in `*wait`.
std::optional<std::string> TaskDoubt(const TaskFacts &task, UntimedWait *wait) {
  std::string who = absl::StrCat("task ", task.tid, " (", task.name, ")");
  if (task.state != 'S') {
    return absl::StrCat(who, " is in state ", std::string(1, task.state));
  }
  if (!task.syscall.has_value()) {
    return absl::StrCat(who, " is not in a system call that could be read");
  }
  std::optional<UntimedWait> classified = ClassifyWait(*task.syscall);
  if (!classified.has_value()) {
    return absl::StrCat(who, " is in system call ", task.syscall->number,
                        ", not a wait with no timeout");
  }
  if (!task.pending.has_value() || !task.shared_pending.has_value() ||
      !task.blocked.has_value()) {
    return absl::StrCat(who, "'s signals could not be read");
  }
  uint64_t pending = *task.pending | *task.shared_pending;
  uint64_t deliverable = pending & ~*task.blocked;
  if (classified->swaps_signal_mask ? pending != 0 : deliverable != 0) {
    return absl::StrCat(who, " has a signal pending");
  }
  *wait = *classified;
  return std::nullopt;
}

// Why something is in flight or armed, or could not be read to say it is not,
// or nullopt when nothing is: block requests, TCP queues and timers, dirty
// pages (which become block requests and FUSE writes later, and which the
// block count does not see queued above the driver), the armed timers, and
// last the FUSE requests, since asking for those mounts fusectl.
std::optional<std::string> InFlightDoubt(const Snapshot &snapshot,
                                         bool *fuse_unread) {
  if (!snapshot.blocks_in_flight.has_value()) {
    return "the block devices' requests in flight could not be read";
  }
  if (*snapshot.blocks_in_flight != 0) return "a block request is in flight";
  if (!snapshot.sockets_busy.has_value()) {
    return "the TCP sockets could not be read";
  }
  if (*snapshot.sockets_busy) {
    return "a TCP socket has queued bytes or a timer";
  }
  if (!snapshot.dirty_kib.has_value()) {
    return "the dirty and writeback pages could not be read";
  }
  if (*snapshot.dirty_kib != 0) return "dirty or writeback pages remain";
  if (!snapshot.timers.has_value()) return "timer_list could not be read";
  for (const std::string &function : *snapshot.timers) {
    if (!absl::c_linear_search(kHousekeepingTimers, function)) {
      return absl::StrCat("a timer not known to be housekeeping is armed: ",
                          function);
    }
  }
  if (!snapshot.fuse_waiting.has_value()) {
    *fuse_unread = true;
    return "the FUSE connections' waiting requests could not be read";
  }
  if (*snapshot.fuse_waiting != 0) return "a FUSE request is waiting";
  return std::nullopt;
}

// The TCP sockets read are those of pid 1's network namespace: a task of
// another could wait for a socket the snapshot does not see.
std::optional<std::string> NetNamespaceDoubt(const TaskFacts &task,
                                             const TaskFacts &init) {
  if (task.net_ns.has_value() && task.net_ns == init.net_ns) {
    return std::nullopt;
  }
  return absl::StrCat("task ", task.tid, " (", task.name,
                      ") is not in pid 1's network namespace");
}

Decision Doubt(std::string why) {
  Decision decision;
  decision.doubt = std::move(why);
  return decision;
}

}  // namespace

namespace {

// Why `task`, which waits as `wait`, waits on the harness, which waits on the
// host (a waker outside the guest): a flight_recorder helper (stop, drain,
// flush, waitexit) is polling for the recorder's daemon, which drains the
// console port; and a task in wait4 whose children are all the harness's is
// waiting for one of them.
std::optional<std::string> HarnessDoubt(const Snapshot &snapshot,
                                        const TaskFacts &task,
                                        const UntimedWait &wait,
                                        const std::vector<int64_t> &harness) {
  if (task.name == kFlightRecorderName && task.tgid != kInitPid) {
    return absl::StrCat("task ", task.tid,
                        " is a flight_recorder helper, which waits for the "
                        "recorder's daemon and so for the host");
  }
  if (!wait.waits_for_child) return std::nullopt;
  bool children = false;
  bool all_harness = true;
  for (const TaskFacts &other : snapshot.tasks) {
    if (other.tid != other.tgid || other.ppid != task.tgid) continue;
    children = true;
    all_harness = all_harness && IsExcluded(other, harness);
  }
  if (!children || !all_harness) return std::nullopt;
  return absl::StrCat("task ", task.tid, " (", task.name,
                      ") waits only for processes of the harness");
}

}  // namespace

namespace {

// Why `task`, one of the test's, is not in an untimed wait that nothing
// wakes; else adds it to `decision->waiters`.
std::optional<std::string> WaiterDoubt(const Snapshot &snapshot,
                                       const TaskFacts &task,
                                       const TaskFacts &init,
                                       const std::vector<int64_t> &harness,
                                       Decision *decision) {
  if (std::optional<std::string> why = NetNamespaceDoubt(task, init)) {
    return why;
  }
  UntimedWait wait;
  if (std::optional<std::string> why = TaskDoubt(task, &wait)) return why;
  if (std::optional<std::string> why =
          HarnessDoubt(snapshot, task, wait, harness)) {
    return why;
  }
  decision->waiters.push_back(
      Waiter{.tid = task.tid, .name = task.name, .wait = wait.text});
  return std::nullopt;
}

}  // namespace

Decision Decide(const Snapshot &snapshot, const std::vector<int64_t> &harness) {
  const TaskFacts *init = nullptr;
  for (const TaskFacts &task : snapshot.tasks) {
    if (task.tid == kInitPid) {
      init = &task;
    }
  }
  if (init == nullptr) return Doubt("pid 1 was not seen");
  UntimedWait init_wait;
  if (std::optional<std::string> why = TaskDoubt(*init, &init_wait)) {
    return Doubt(*why);
  }
  if (!init_wait.waits_for_child) {
    return Doubt("pid 1 does not wait for a child");
  }
  if (std::optional<std::string> why =
          HarnessDoubt(snapshot, *init, init_wait, harness)) {
    return Doubt(*why);
  }
  Decision decision;
  for (const TaskFacts &task : snapshot.tasks) {
    if (IsExcluded(task, harness)) continue;
    if (std::optional<std::string> why =
            WaiterDoubt(snapshot, task, *init, harness, &decision)) {
      decision = Doubt(*why);
      return decision;
    }
  }
  if (decision.waiters.empty()) {
    decision = Doubt("the test has no task");
    return decision;
  }
  bool fuse_unread = false;
  if (std::optional<std::string> why = InFlightDoubt(snapshot, &fuse_unread)) {
    decision = Doubt(*why);
    decision.fuse_unread = fuse_unread;
    return decision;
  }
  decision.deadlocked = true;
  return decision;
}

bool SameState(const Snapshot &before, const Snapshot &now,
               const std::vector<int64_t> &harness) {
  auto compared = [&harness](const Snapshot &snapshot) {
    std::vector<const TaskFacts *> tasks;
    for (const TaskFacts &task : snapshot.tasks) {
      if (task.tgid == kInitPid || !IsExcluded(task, harness)) {
        tasks.push_back(&task);
      }
    }
    return tasks;
  };
  std::vector<const TaskFacts *> was = compared(before);
  std::vector<const TaskFacts *> is = compared(now);
  if (was.size() != is.size()) return false;
  for (size_t i = 0; i < is.size(); ++i) {
    const TaskFacts &a = *was[i];
    const TaskFacts &b = *is[i];
    if (a.tid != b.tid || a.tgid != b.tgid || a.name != b.name ||
        a.state != b.state || !a.syscall.has_value() ||
        a.syscall != b.syscall || !a.voluntary_switches.has_value() ||
        a.voluntary_switches != b.voluntary_switches ||
        !a.involuntary_switches.has_value() ||
        a.involuntary_switches != b.involuntary_switches) {
      return false;
    }
  }
  return true;
}

namespace {

// The task `tid` of `tgid` under `proc`, or nullopt for a kernel thread or one
// that went.
std::optional<TaskFacts> ReadTask(std::string_view proc, std::string_view tgid,
                                  std::string_view tid, bool with_syscall) {
  std::string dir = absl::StrCat(proc, "/", tgid, "/task/", tid);
  std::optional<StatLine> stat =
      ParseStat(ReadFileText(absl::StrCat(dir, "/stat")));
  if (!stat.has_value() || stat->kernel_thread) return std::nullopt;
  TaskFacts task;
  task.name = stat->name;
  task.state = stat->state;
  task.ppid = stat->ppid;
  std::optional<int64_t> tid_number = Decimal(tid);
  std::optional<int64_t> tgid_number = Decimal(tgid);
  if (!tid_number.has_value() || !tgid_number.has_value()) return std::nullopt;
  task.tid = *tid_number;
  task.tgid = *tgid_number;
  std::string status = ReadFileText(absl::StrCat(dir, "/status"));
  auto hex = [&status](std::string_view key) -> std::optional<uint64_t> {
    std::optional<std::string_view> value = StatusValue(status, key);
    return value.has_value() ? Hex(*value) : std::nullopt;
  };
  auto number = [&status](std::string_view key) -> std::optional<int64_t> {
    std::optional<std::string_view> value = StatusValue(status, key);
    return value.has_value() ? Decimal(*value) : std::nullopt;
  };
  task.pending = hex("SigPnd:");
  task.shared_pending = hex("ShdPnd:");
  task.blocked = hex("SigBlk:");
  task.voluntary_switches = number("voluntary_ctxt_switches:");
  task.involuntary_switches = number("nonvoluntary_ctxt_switches:");
  absl::StatusOr<std::string> net_ns =
      syscalls::readlink(absl::StrCat(dir, "/ns/net"));
  task.net_ns =
      net_ns.ok() ? std::optional<std::string>(*net_ns) : std::nullopt;
  if (with_syscall && task.state == 'S') {
    task.syscall = ParseSyscall(ReadFileText(absl::StrCat(dir, "/syscall")));
  }
  return task;
}

// Both numbers of a block device's `inflight` file, summed.
std::optional<int64_t> BlocksInFlight(std::string_view sys) {
  std::optional<std::vector<std::string>> devices =
      Names(absl::StrCat(sys, "/block"));
  if (!devices.has_value()) return std::nullopt;
  int64_t total = 0;
  for (const std::string &device : *devices) {
    std::string text =
        ReadFileText(absl::StrCat(sys, "/block/", device, "/inflight"));
    std::vector<std::string_view> words = absl::StrSplit(
        absl::StripAsciiWhitespace(text), ' ', absl::SkipEmpty());
    if (words.size() != 2) return std::nullopt;
    for (std::string_view word : words) {
      std::optional<int64_t> count = Decimal(word);
      if (!count.has_value() || *count < 0) return std::nullopt;
      total += *count;
    }
  }
  return total;
}

// The KiB of the meminfo line `key` ("Dirty:"), or nullopt.
std::optional<int64_t> MeminfoKib(std::string_view meminfo,
                                  std::string_view key) {
  for (std::string_view line : absl::StrSplit(meminfo, '\n')) {
    if (!absl::StartsWith(line, key)) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(absl::StripAsciiWhitespace(line.substr(key.size())), ' ',
                       absl::SkipEmpty());
    std::optional<int64_t> kib =
        words.empty() ? std::nullopt : Decimal(words[0]);
    return kib.has_value() && *kib >= 0 ? kib : std::nullopt;
  }
  return std::nullopt;
}

// Dirty, Writeback and WritebackTmp of /proc/meminfo, summed; nullopt if
// Dirty or Writeback is not there (WritebackTmp is not on every kernel).
std::optional<int64_t> DirtyKib(std::string_view proc) {
  std::string text = ReadFileText(absl::StrCat(proc, "/meminfo"));
  std::optional<int64_t> dirty = MeminfoKib(text, "Dirty:");
  std::optional<int64_t> writeback = MeminfoKib(text, "Writeback:");
  if (!dirty.has_value() || !writeback.has_value()) return std::nullopt;
  return *dirty + *writeback + MeminfoKib(text, "WritebackTmp:").value_or(0);
}

std::optional<int64_t> FuseWaiting(const FileDescriptor *control,
                                   int64_t control_type) {
  // Only a fusectl mount says how many requests wait: an empty sysfs
  // directory of /sys/fs/fuse/connections, which nothing mounted on, would
  // read as none.
  if (control == nullptr) return std::nullopt;
  bool mounted = FilesystemTypeOf(*control) == control_type;
  if (!mounted) return std::nullopt;
  absl::StatusOr<std::vector<std::string>> connections =
      NameListAt(*control, ".");
  int64_t total = 0;
  for (const std::string &connection :
       connections.value_or(std::vector<std::string>())) {
    std::string text =
        ReadFileStatusAt(*control, connection + "/waiting").value_or("");
    std::optional<int64_t> waiting = Decimal(absl::StripAsciiWhitespace(text));
    if (!waiting.has_value() || *waiting < 0) return std::nullopt;
    total += *waiting;
  }
  return connections.ok() ? std::optional<int64_t>(total) : std::nullopt;
}

// Whether a row of /proc/net/tcp (or tcp6) has queued bytes or a timer armed;
// nullopt for a file that is not one.
std::optional<bool> TcpBusy(std::string_view text) {
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  if (lines.empty() || !absl::StrContains(lines[0], "tx_queue")) {
    return std::nullopt;
  }
  for (size_t i = 1; i < lines.size(); ++i) {
    std::vector<std::string_view> columns =
        absl::StrSplit(lines[i], ' ', absl::SkipEmpty());
    if (columns.size() < kTcpMinColumns) return std::nullopt;
    std::vector<std::string_view> queues =
        absl::StrSplit(columns[kTcpQueueColumn], ':');
    std::vector<std::string_view> timer =
        absl::StrSplit(columns[kTcpTimerColumn], ':');
    if (queues.size() != 2 || timer.size() != 2) return std::nullopt;
    std::optional<uint64_t> tx = Hex(queues[0]);
    std::optional<uint64_t> rx = Hex(queues[1]);
    std::optional<uint64_t> armed = Hex(timer[0]);
    if (!tx.has_value() || !rx.has_value() || !armed.has_value()) {
      return std::nullopt;
    }
    if (*tx != 0 || *rx != 0 || *armed != 0) return true;
  }
  return false;
}

std::optional<bool> SocketsBusy(std::string_view proc) {
  std::optional<bool> busy =
      TcpBusy(ReadFileText(absl::StrCat(proc, "/net/tcp")));
  if (!busy.has_value()) return busy;
  std::string v6_text = ReadFileText(absl::StrCat(proc, "/net/tcp6"));
  // A kernel without IPv6 has no such file.
  if (!v6_text.empty()) {
    std::optional<bool> v6 = TcpBusy(v6_text);
    if (v6.has_value()) {
      busy = *busy || *v6;
    } else {
      busy.reset();
    }
  }
  return busy;
}

std::optional<std::vector<std::string>> TimerFunctions(std::string_view proc) {
  std::string text = ReadFileText(absl::StrCat(proc, "/timer_list"));
  if (text.empty()) return std::nullopt;
  std::vector<std::string> functions;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    // " #0: <0000000000000000>, tick_nohz_handler, S:01"
    if (!absl::StartsWith(line, " #")) continue;
    size_t close = line.find(kTimerSeparator);
    if (close == std::string_view::npos) continue;
    std::string_view rest = line.substr(close + kTimerSeparator.size());
    functions.emplace_back(rest.substr(0, rest.find(',')));
  }
  return functions;
}

}  // namespace

namespace {

// The tasks of the process `pid` unless it is a kernel thread.
void ReadProcessTasks(std::string_view proc, const std::string &pid,
                      bool with_syscalls, std::vector<TaskFacts> *tasks) {
  // A kernel thread is a process of one task: its leader's stat says so
  // without listing its tasks, and there are dozens of them.
  std::optional<StatLine> leader =
      ParseStat(ReadFileText(absl::StrCat(proc, "/", pid, "/stat")));
  if (!leader.has_value() || leader->kernel_thread) return;
  std::optional<std::vector<std::string>> tids =
      Names(absl::StrCat(proc, "/", pid, "/task"));
  if (!tids.has_value()) return;
  for (const std::string &tid : *tids) {
    if (!AllDigits(tid)) continue;
    std::optional<TaskFacts> task = ReadTask(proc, pid, tid, with_syscalls);
    if (task.has_value()) tasks->push_back(std::move(*task));
  }
}

// The tasks of `proc` that are not kernel threads, by tid, with their system
// calls if `with_syscalls`.
std::vector<TaskFacts> ReadTasks(std::string_view proc, bool with_syscalls) {
  std::vector<TaskFacts> tasks;
  std::optional<std::vector<std::string>> pids = Names(proc);
  if (!pids.has_value()) return tasks;
  for (const std::string &pid : *pids) {
    if (AllDigits(pid)) ReadProcessTasks(proc, pid, with_syscalls, &tasks);
  }
  absl::c_sort(tasks, [](const TaskFacts &a, const TaskFacts &b) {
    return a.tid < b.tid;
  });
  return tasks;
}

// Whether every task that counts (pid 1 and the test's) is asleep: the
// others, the sampler and the harness's helpers, run between any two looks.
bool AllAsleep(const std::vector<TaskFacts> &tasks,
               const std::vector<int64_t> &harness) {
  return absl::c_all_of(tasks, [&harness](const TaskFacts &task) {
    bool counts = task.tgid == kInitPid || !IsExcluded(task, harness);
    return !counts || task.state == 'S';
  });
}

}  // namespace

Snapshot ReadSnapshot(std::string_view proc, std::string_view sys,
                      const std::vector<int64_t> &harness,
                      const FileDescriptor *fuse_control,
                      int64_t fuse_control_type) {
  Snapshot snapshot;
  snapshot.tasks = ReadTasks(proc, false);
  if (!AllAsleep(snapshot.tasks, harness)) return snapshot;
  snapshot.tasks = ReadTasks(proc, true);
  snapshot.blocks_in_flight = BlocksInFlight(sys);
  snapshot.dirty_kib = DirtyKib(proc);
  snapshot.fuse_waiting = FuseWaiting(fuse_control, fuse_control_type);
  snapshot.sockets_busy = SocketsBusy(proc);
  snapshot.timers = TimerFunctions(proc);
  return snapshot;
}

std::string ReadTextFile(std::string_view path) { return ReadFileText(path); }

bool WriteTextFile(std::string_view path, std::string_view text) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_WRONLY);
  return fd.ok() && BackingWrite(*fd, text.data(), text.size()).ok();
}

std::vector<int64_t> HarnessTgids(int64_t sampler, std::string_view pid_file,
                                  std::string_view proc) {
  std::vector<int64_t> tgids = {sampler};
  // "PID\nSTART\n": the daemon's pid and its start time. The file outlives the
  // daemon and its pid can be reused, but a pid and a start time name one
  // process for the whole boot: the start time is the task's start_boottime
  // (fs/proc/array.c:do_task_stat prints start_boottime as field 22) and
  // kernel/pid.c:alloc_pid takes pids with idr_alloc_cyclic, so a pid comes
  // round again only after the range wraps, to a process that started later;
  // both read in the sources of Linux 6.18.68 and 6.12.122.
  std::string text = ReadFileText(pid_file);
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  if (words.size() != 2) return tgids;
  std::optional<int64_t> recorder = Decimal(words[0]);
  if (!recorder.has_value()) return tgids;
  if (StartTime(proc, words[0]) == words[1]) tgids.push_back(*recorder);
  return tgids;
}

DeadlockWatch::Action DeadlockWatch::Observe(
    Snapshot now, const Decision &decision,
    const std::vector<int64_t> &harness) {
  if (reported_) return Action::kNothing;
  if (!decision.deadlocked) {
    before_.reset();
    return Action::kNothing;
  }
  bool again = before_.has_value() && SameState(*before_, now, harness);
  before_ = std::move(now);
  reported_ = again;
  return again ? Action::kReport : Action::kNothing;
}

absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

int64_t FilesystemTypeOf(const FileDescriptor &fd) {
  absl::StatusOr<struct statfs> fs = BackingFstatfs(fd);
  return fs.ok() ? static_cast<int64_t>(fs->f_type) : -1;
}

std::string DeadlockLines(const Decision &decision) {
  std::string text = absl::StrCat(kDeadlockHeader, "\n");
  for (const Waiter &waiter : decision.waiters) {
    absl::StrAppend(&text, "DCFS-DEADLOCK-TASK pid=", waiter.tid,
                    " name=", waiter.name, " waits=", waiter.wait, "\n");
  }
  return text;
}

}  // namespace dcfs
