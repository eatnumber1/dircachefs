// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Helpers for running dcfs from the benchmarks and reading its memory use.
#ifndef DCFS_BENCH_PROCESS_H_
#define DCFS_BENCH_PROCESS_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"

namespace dcfs {

// The mount options dcfs runs with: in the foreground, over the cache `db`,
// with each flag as an option. The dashes that a flag may begin with are
// dropped.
std::string BenchMountOptions(const std::string &db,
                              const std::vector<std::string> &flags);

class BenchDcfsProcess {
 public:
  // Forks and execs `mount.dcfs -o foreground,cache_db=db,... src
  // mnt` (each flag a mount option), and waits until `mnt` is mounted;
  // an error if the daemon exits first.
  absl::Status Start(const std::string &dcfs, const std::string &src,
                     const std::string &db, const std::string &mnt,
                     const std::vector<std::string> &flags);
  // SIGTERM and wait: dcfs unmounts itself and shuts down cleanly.
  void Stop();
  // SIGKILL, wait, and lazily unmount the dead mount: an unclean shutdown.
  void Crash();

  pid_t pid() const { return pid_; }
  const std::string &mnt() const { return mnt_; }

 private:
  // Waits until `mnt_` is in /proc/self/mountinfo; an error if the daemon
  // exits first.
  absl::Status WaitMounted();

  pid_t pid_ = -1;
  std::string mnt_;
};

bool BenchIsMounted(const std::string &mnt);

// VmRSS of `pid` in bytes, or 0.
uint64_t BenchRssBytes(pid_t pid);

// The VmRSS of the text of `pid`'s /proc/PID/status, in bytes; 0 when it has
// no such line, and 0 after saying so on standard error when the line holds
// no number.
uint64_t BenchRssFromStatus(std::string_view status, pid_t pid);

// sync(); echo `what` > /proc/sys/vm/drop_caches.
void BenchDropCaches(int what);

}  // namespace dcfs

#endif  // DCFS_BENCH_PROCESS_H_
