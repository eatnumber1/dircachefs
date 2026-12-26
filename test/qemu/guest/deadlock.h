// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DEADLOCK_H_
#define TEST_QEMU_GUEST_DEADLOCK_H_

// The guest's deadlock detector (row F1646; guest/mem_sampler_main.cc runs
// it): whether every task of the test waits with no timeout and nothing could
// wake one. The state is stable, so two looks with nothing changed decide it,
// and no duration decides anything (the time between looks is only the
// sampler's CPU). The decision is one pure function over a Snapshot, and it
// is conservative by construction: a fact not read, parsed or classified is
// doubt, and doubt is silence, the hour's limit and its dump staying behind.
// test/qemu/README.md, "Deadlock detector", lists every condition, who the
// test is, and what is not caught (the systemd guest is not armed).
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/guest/flight_recorder.h"

namespace dcfs {

// The arguments of a system call (x86-64: at most six).
inline constexpr size_t kSyscallArgCount = 6;

// The system call a task is in, as /proc/PID/syscall says.
struct SyscallFacts {
  int64_t number = 0;
  std::array<uint64_t, kSyscallArgCount> args{};
  bool operator==(const SyscallFacts &) const = default;
};

// What one task of the guest shows. A field that could not be read is
// nullopt (the task is then doubt).
struct TaskFacts {
  int64_t tid = 0;
  int64_t tgid = 0;
  int64_t ppid = 0;  // the parent's tgid
  std::string name;
  char state = '?';
  std::optional<SyscallFacts> syscall;
  std::optional<uint64_t> pending;         // SigPnd
  std::optional<uint64_t> shared_pending;  // ShdPnd
  std::optional<uint64_t> blocked;         // SigBlk
  std::optional<std::string> net_ns;       // the link of ns/net: "net:[ID]"
  std::optional<int64_t> voluntary_switches;
  std::optional<int64_t> involuntary_switches;
};

// Everything the decision reads. Kernel threads are not in `tasks`. A fact
// that was not read (a task was running, or the file is not there) is
// nullopt.
struct Snapshot {
  std::vector<TaskFacts> tasks;             // by tid
  std::optional<int64_t> blocks_in_flight;  // all devices, reads+writes
  std::optional<int64_t> fuse_waiting;  // all connections; nullopt: fusectl is
                                        // not mounted there
  std::optional<int64_t> dirty_kib;     // Dirty + Writeback + WritebackTmp
  std::optional<bool> sockets_busy;     // TCP queues or timers
  std::optional<std::vector<std::string>> timers;  // functions of timer_list
};

// A task of the deadlock: what it waits in.
struct Waiter {
  int64_t tid = 0;
  std::string name;
  std::string wait;  // "poll with timeout -1"
};

struct Decision {
  bool deadlocked = false;
  // The doubt is that the FUSE connections could not be read, and nothing else
  // before it: every task waits with no timeout and no block request is in
  // flight. The sampler mounts fusectl once at its start (a guest can declare
  // it never does: SamplerMountsFusectl), so that this is the doubt of that
  // guest alone, and it stays doubt.
  bool fuse_unread = false;
  std::vector<Waiter> waiters;  // the test's tasks; empty unless deadlocked
  std::string doubt;            // why not, when not
};

// The wait of `sc` if it has no timeout, as "poll with timeout -1" and
// the like, and whether it swaps the signal mask; nullopt for any other call.
struct UntimedWait {
  std::string text;
  bool swaps_signal_mask = false;
  bool waits_for_child = false;
};
std::optional<UntimedWait> ClassifyWait(const SyscallFacts &sc);

// Whether `snapshot` is a deadlock of the test. `harness` is the tgids of the
// processes that are not the test: the sampler and the flight recorder's
// daemon (HarnessTgids), by tgid and never by name.
Decision Decide(const Snapshot &snapshot, const std::vector<int64_t> &harness);

// Whether the tasks of the two snapshots are the same, in the same system
// calls, and none ran between them (condition 5). The harness's processes are
// not compared: they run between any two looks.
bool SameState(const Snapshot &before, const Snapshot &now,
               const std::vector<int64_t> &harness);

// Reads a Snapshot from `proc` (/proc) and `sys` (/sys), `harness` being the
// processes that are not the test. It reads the system calls and the rest
// only when every task but those is asleep, so that the common look costs one
// stat and one status per task. `fuse_control` is a fusectl mount (dcfs's
// MountFusectl: detached, in no mount table, so no test sees it): the FUSE
// connections' waiting requests are read from it, and are unread (nullopt)
// with none or one that is not of `fuse_control_type`.
Snapshot ReadSnapshot(std::string_view proc, std::string_view sys,
                      const std::vector<int64_t> &harness,
                      const FileDescriptor *fuse_control = nullptr,
                      int64_t fuse_control_type = kFusectlSuperMagic);

// The tgids of the harness: `sampler`, and the flight recorder's daemon if
// `pid_file` ("PID\nSTART\n", written by the daemon: its pid and its start
// time) names a process whose start time under `proc` is START. The file is
// never removed, so a pid it names may be a later process's: only the pair is
// proof. An unproven pid is no exclusion.
std::vector<int64_t> HarnessTgids(
    int64_t sampler, std::string_view pid_file = kFlightRecorderPidFile,
    std::string_view proc = "/proc");

// What a look does, and the guest's one report of a deadlock: two looks in a
// row that find the same deadlock end the guest, and a guest that could not be
// ended is reported once.
class DeadlockWatch {
 public:
  enum class Action {
    kNothing,
    kReport,  // say the deadlock and end the guest, once
  };

  // The action for the look that read `now` and decided `decision`.
  Action Observe(Snapshot now, const Decision &decision,
                 const std::vector<int64_t> &harness);

 private:
  std::optional<Snapshot> before_;
  bool reported_ = false;
};

// The whole text of the file at `path`, "" if it cannot be read; and writes
// `text` to the file at `path` (a /proc file such as sysrq-trigger), false if
// it cannot be opened or written.
std::string ReadTextFile(std::string_view path);
bool WriteTextFile(std::string_view path, std::string_view text);

// An open directory: the made-up fusectl mount point of a test of ReadSnapshot.
absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path);

// The f_type of the file system of `fd`, or -1.
int64_t FilesystemTypeOf(const FileDescriptor &fd);

// The console text of a deadlock: a header line, one line per task, every line
// starting DCFS-DEADLOCK (test/qemu/deadlock_verdict.h: the runners' verdicts
// read it).
std::string DeadlockLines(const Decision &decision);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DEADLOCK_H_
