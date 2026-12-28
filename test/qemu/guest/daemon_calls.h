// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The system calls of a running daemon, read from what strace says of it and
// not from the daemon's own accounting, and the budgets that hold their counts
// (test/qemu/README.md, "Syscall traces").
#ifndef TEST_QEMU_GUEST_DAEMON_CALLS_H_
#define TEST_QEMU_GUEST_DAEMON_CALLS_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"

namespace dcfs {

// Where the file of a call lies: its path, or that of its descriptor.
enum class CallKind {
  // In the source. dcfs reads it through a clone of its mount that no mount
  // table reaches, so that /proc/self/fd shows its objects from the clone's
  // root (fs/d_path.c:__prepend_path, Linux v6.18), and an object opened by its
  // handle as "/". dcfs never opens "/" itself, so any absolute path of a
  // descriptor is one of the source, but for the cache's, /proc's and /dev's.
  kBacking,
  // /proc/<pid>/fd/N: how dcfs reaches an object of the source by its
  // descriptor.
  kProcfd,
  // Anything else, which no operation should make.
  kOther,
  kCache,  // in the cache database's directory
  kProc,   // elsewhere in /proc
  kFuse,   // /dev/fuse
  // A read of /sys/devices/.../stat, a disk's I/O counters, by which dcfs knows
  // whether the disks were used (dcfs/disk_counters.h): from memory, never from
  // a disk. How many depends on the time that passes, so neither a golden nor a
  // count has it; //tools/parser_proof:spinup_monitor holds when dcfs looks.
  kDiskStat,
  kLog,  // a write to descriptor 2
  // UBSan's, not the daemon's: the first time that its vptr check sees a pair
  // of a static and a dynamic type, it probes whether the vtable's prefix can
  // be read (compiler-rt's IsAccessibleMemoryRange) with a pipe of its own.
  // Only that exact sequence, and only in a build with UBSan.
  kSanitizer,
};

struct DaemonCall {
  std::string name;
  CallKind kind = CallKind::kOther;
  std::string error;  // the errno's name, or empty for a success

  // "name(kind)", and " !ERRNO" after it for a failure.
  std::string Line() const;
};

struct DaemonPaths {
  std::string source;
  std::string cache;  // the cache database's directory
};

// The calls in `log`, the output of strace -f -y, in its order. A mapping of
// anonymous memory is left out.
std::vector<DaemonCall> DaemonCallsIn(std::string_view log,
                                      const DaemonPaths &paths, bool ubsan);

// The lines of the calls that a golden holds: kBacking, kProcfd and kOther.
std::vector<std::string> GoldenLines(std::span<const DaemonCall> calls);

// By what is counted.
using CallCounts = absl::btree_map<std::string, int64_t>;

// The number of calls of each kind but kDiskStat, 0 too, and as "sync" that of
// the fsync, fdatasync and syncfs of any kind.
CallCounts CountCalls(std::span<const DaemonCall> calls);

// What is wrong with the `counts` of `operation`, a line each. `budgets` has a
// line "OPERATION COUNTED MOST" for each count that is held, and comments. An
// operation without a budget is wrong, as is a budget whose count is absent.
std::vector<std::string> BudgetProblems(std::string_view budgets,
                                        std::string_view operation,
                                        const CallCounts &counts);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_CALLS_H_
