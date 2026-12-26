// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DCFS_XFSTESTS_PLAN_H_
#define TEST_QEMU_GUEST_DCFS_XFSTESTS_PLAN_H_

// Which of xfstests' tests a guest of dcfs runs: what the kernel command line
// asks for, applied to dcfs's lists (guest/xfstests.*).
//
//   xfstests_shard=N xfstests_shards=K  the guest's part of its set
//   xfstests_set=slow                   the slow set, not the normal one
//   xfstests_heavy=ID,ID                tests that are in no shard, and
//   xfstests_one=ID                     the guest of one of them
//   xfstests_notrun=1                   only the tests that the other guests
//                                       skip (xfstests.skipped_reasons)
//   xfstests_batch=N                    tests given to one `check`
//   xfstests_run=ID,ID                  just these, whose outcome is judged
//   xfstests_gate=1                     only with this word
//   xfstests_native=1                   without dcfs: no outcome is judged
//   dcfs_xfs_mkfs=OPTION,OPTION         the options of mkfs for an xfs (each
//                                       file system has its word)
//
// The normal set is the group "auto" without the excluded and the slow tests;
// a test's shard is a hash of its name. The slow set keeps the order of its
// lists, which is by cost, and shard N has the tests at N, N + K, ...: with K
// half of their number, each heavy test is with a light one.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {

struct DcfsXfstestsPlan {
  std::vector<std::string> ids;
  // What the outcome of each must be, if `judged`.
  XfstestsLists lists;
  bool judged;
  bool native;
  size_t batch;
  std::vector<std::string> mkfs_options;
};

// Returns the text of one of dcfs's lists by its name ("xfstests.excluded"), or
// of xfstests' own "group.list".
using XfstestsListReader =
    absl::FunctionRef<absl::StatusOr<std::string>(std::string_view name)>;

// The plan of the guest whose kernel has the command line `cmdline` and whose
// disks have the file system `fstype` ("ext4"). `guest` is "qemu" or "uml", as
// for XfstestsUnexpected. An error if the lists contradict themselves
// (XfstestsListProblems), or if the words name no shard or no test there is: a
// guest that ran nothing by mistake would pass.
absl::StatusOr<DcfsXfstestsPlan> PlanDcfsXfstests(std::string_view cmdline,
                                                  std::string_view fstype,
                                                  std::string_view guest,
                                                  XfstestsListReader read);

// The verdict on a run of `plan` in a guest of the kind `guest`: `results`, its
// error if the tests could not be run; `ended`, how the counts of what the
// tests cost and the unmounts at the end went; and `log`, all that dcfs logged.
// Nothing but dcfs changes the backing file systems, so dcfs must not have
// noticed a change that it did not make. Of several errors the outcome of the
// tests is named first. Results and log are not judged if `plan` is not, but
// must be there.
absl::Status DcfsXfstestsVerdict(
    const DcfsXfstestsPlan &plan,
    const absl::StatusOr<std::vector<XfstestsResult>> &results,
    const absl::Status &ended,
    const absl::StatusOr<std::vector<std::string>> &log,
    std::string_view guest);

// The value of the last word `name=value` of `cmdline`, empty if it has none.
std::string_view CommandLineWord(std::string_view cmdline,
                                 std::string_view name);

// The tests of `plan` as they are given to one `check` each. Without dcfs a
// test that writes to the raw scratch disk ends its batch: the next one starts
// with a new file system.
std::vector<std::span<const std::string>> Batches(const DcfsXfstestsPlan &plan);

// What a test used: of the clock, of the CPU by the processes that run dcfs's
// code, and of the disks.
struct XfstestsCost {
  int64_t seconds = 0;
  uint64_t cpu_usec = 0;
  // Reads, writes, sectors read, sectors written and flushes.
  static constexpr size_t kDiskCounts = 5;
  std::array<int64_t, kDiskCounts> disks = {};

  // The cost from `before` to this.
  XfstestsCost Since(const XfstestsCost &before) const;
};

// "xfstests: ID STATUS Ns dcfs-cpu=...s reads=...": the line of a test in the
// guest's log, which scripts/xfstests_costs.py reads, with the reason of a test
// that did not run and the evidence of one that failed.
std::string XfstestsCostLine(const XfstestsResult &result,
                             const XfstestsCost &cost);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DCFS_XFSTESTS_PLAN_H_
