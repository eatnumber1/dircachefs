// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Helpers for running dcfs from the benchmarks and reading its memory use.
#ifndef DCFS_BENCH_PROCESS_H_
#define DCFS_BENCH_PROCESS_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

class BenchDcfsProcess {
 public:
  // Forks and execs `mount.dcfs -o dcfs.fstype=bind,dcfs.cache_db=db,... src
  // mnt` (each flag a dcfs.<flag> option). Does not
  // wait for the mount: see WaitMounted.
  bool Start(const std::string &dcfs, const std::string &src,
             const std::string &db, const std::string &mnt,
             const std::vector<std::string> &flags);
  // Waits up to `seconds` for `mnt` to appear in /proc/self/mountinfo (and
  // the daemon to still be alive).
  bool WaitMounted(int seconds);
  // SIGTERM and wait: dcfs unmounts itself and shuts down cleanly.
  void Stop();
  // SIGKILL, wait, and lazily unmount the dead mount: an unclean shutdown.
  void Crash();

  pid_t pid() const { return pid_; }
  const std::string &mnt() const { return mnt_; }

 private:
  pid_t pid_ = -1;
  std::string mnt_;
};

bool BenchIsMounted(const std::string &mnt);

// Sleeps for `micros` microseconds.
void BenchSleepMicros(long micros);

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
