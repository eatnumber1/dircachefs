// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_IO_COUNTS_H_
#define DCFS_TESTONLY_IO_COUNTS_H_

// What the daemon asks of its files, exact, in the testonly checking daemon
// (plain build) only. "cache" is what SQLite asks of its VFS (a shim over the
// default VFS and one over unix-excl, io_counts_vfs.cc); "backing" is the
// daemon's own positional reads and writes, syncs and resizes, counted at the
// libc calls by link-time
// `--wrap` (io_counts_wraps.cc), SQLite's own muted. No system call is added
// to any I/O (classified by VFS and by call, not by descriptor), so no strace
// golden or budget and no virtual time moves. Not seen: the kernel's own I/O
// on a backing file (FUSE passthrough).
#include <cstdint>
#include <string>

namespace dcfs {

// Counts of one kind of file.
struct IoClassCounts {
  int64_t read_calls = 0;
  int64_t read_bytes = 0;
  int64_t write_calls = 0;
  int64_t write_bytes = 0;
  int64_t sync_calls = 0;
  int64_t resize_calls = 0;
};

struct IoCounts {
  IoClassCounts cache;
  IoClassCounts backing;
};

// The counts so far.
IoCounts IoCountsNow();

// The counts as lines "io.<class>.<metric> <n>" (the counters file's form).
std::string IoCountsText();

// While one is alive on this thread, the calls it makes are not counted: the
// counters publishing their own file.
class IoCountsMute {
 public:
  IoCountsMute();
  ~IoCountsMute();
  IoCountsMute(const IoCountsMute &) = delete;
  IoCountsMute &operator=(const IoCountsMute &) = delete;
  IoCountsMute(IoCountsMute &&) = delete;
  IoCountsMute &operator=(IoCountsMute &&) = delete;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_IO_COUNTS_H_
