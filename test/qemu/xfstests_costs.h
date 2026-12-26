// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where the slow xfstests cases spend their time. An xfstests guest prints a
// line per test (XfstestsCostLine):
//
//   xfstests: generic/001 pass 12s dcfs-cpu=2.500s reads=10 writes=40
//   sectors_read=80 sectors_written=900 flushes=30
//
// (one line): the wall time, the CPU of the processes that run dcfs's code (the
// daemon's cgroup, exact, daemons that have ended included), and the I/O of the
// disks since the end of the test before. A shard run natively
// (xfstests_native=1) prints the same lines with no CPU of the daemon's.
#ifndef TEST_QEMU_XFSTESTS_COSTS_H_
#define TEST_QEMU_XFSTESTS_COSTS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct XfstestCost {
  std::string status;
  int64_t wall = 0;  // seconds
  double cpu = 0;    // seconds
  int64_t writes = 0;
  int64_t sectors_written = 0;
  int64_t flushes = 0;
};

// The cost lines of a serial log, by test. A test that ran twice, after a
// retry, keeps its last line.
absl::btree_map<std::string, XfstestCost> ParseXfstestsCosts(
    std::string_view log);

// What dcfs added to a test over the native run.
struct XfstestExtra {
  int64_t native_wall = 0;
  int64_t wall = 0;
  // The part of `wall` the daemon did not compute: it waited for the disk, the
  // kernel or the test. A test whose extra time is mostly this and whose extra
  // flushes are many pays for fsyncs.
  double waiting = 0;
  int64_t writes = 0;
  int64_t sectors_written = 0;
  int64_t flushes = 0;
};

struct XfstestComparison {
  std::string test;
  XfstestCost dcfs;
  // Absent for a test the native run has no line for.
  std::optional<XfstestExtra> extra;
};

// The tests of the dcfs run, the one dcfs slows most first and those with
// nothing to compare last. An error if a log has no cost lines.
absl::StatusOr<std::vector<XfstestComparison>> CompareXfstestsCosts(
    std::string_view dcfs_log, std::string_view native_log);

// `rows` as aligned text with a header, a line each.
std::string XfstestsCostsTable(const std::vector<XfstestComparison> &rows);

}  // namespace dcfs

#endif  // TEST_QEMU_XFSTESTS_COSTS_H_
