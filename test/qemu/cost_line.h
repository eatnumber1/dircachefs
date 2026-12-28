// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_COST_LINE_H_
#define TEST_QEMU_COST_LINE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "test/qemu/environment.h"

namespace dcfs {

// Documentation/admin-guide/iostats.rst: completed plus merged requests,
// sectors and flushes, never elapsed times or discards.
// The five are reads, writes, sectors read, sectors written and flushes.
inline constexpr size_t kDiskCountsSize = 5;
using DiskCounts = std::array<uint64_t, kDiskCountsSize>;

// Whether /sys/block's `block_name` is a disk whose counters are a test's: a
// virtio-blk, SCSI, loop or User-Mode Linux (ubd) disk.
bool IsTestDisk(std::string_view block_name);

// The LUN a SCSI disk's /sys/block/<name>/device link names (its target ends
// in host:channel:target:lun), as guest/init reads it; nullopt when it does
// not end in one.
std::optional<int> ScsiLunOf(std::string_view device_link);

// /sys/block names of SCSI disks and their LUNs.
using ScsiLuns = absl::flat_hash_map<std::string, int>;

// Whether the disk counters can be known: not when the test names a disk
// (`named_disk`, the content of /test/disk0, <device>:<fstype>, empty when it
// has none) and that disk is not among `counted` (the /sys/block names that
// were counted). The disk is the same letter under another name on another
// kernel (vdb is ubdb on UML); other devices, loop0 to loop7 that UML builds
// in, say nothing of it. A SCSI disk's letter is its LUN ('a' is 0), not the
// kernel's name, which follows the order of its probes (guest/init's
// /dev/dcfs-scsi): it is the disk of `luns` with that LUN, if any.
bool DiskCountersKnown(std::string_view named_disk,
                       const std::vector<std::string> &counted,
                       const ScsiLuns &luns);

// The "COST ..." line of cost_report's report: `usage` microseconds of CPU,
// the disks' counters since the baseline (absent when they are not known:
// they and the daemon's io.stat sums, which are per disk, print `?`, not 0),
// and the daemon's cgroup io.stat sums (reads, writes and bytes). They are the
// bios the cgroup's own tasks submit: what a flusher, jbd2 or a syncfs writes
// of the daemon's pages is charged to the root cgroup (docs/design.md, "Whose
// cgroup a write is charged to"), so they are a report, held to nothing.
std::string FormatCostLine(
    uint64_t usage, absl::optional_ref<const DiskCounts> counts,
    const absl::flat_hash_map<std::string, uint64_t> &io);

// " shard=I/N" (I from 1) for shard I-1 of N, as gtest's variables
// GTEST_TOTAL_SHARDS and GTEST_SHARD_INDEX give them, to follow the COST line
// of a shard; empty for a run that is not one.
std::string CostShardWord(std::string_view total, std::string_view index);

// CostShardWord of the process's GTEST_TOTAL_SHARDS and GTEST_SHARD_INDEX.
std::string CostShardWordFromEnvironment();
// CostShardWord of the GTEST variables in `environment`.
std::string CostShardWordFromEnvironment(const Environment &environment);

// The daemon's own counts, by the COST-DAEMON key they are reported under:
// what the daemon did, unlike the block layer's counts of the same run, which
// the kernel's caches and writeback move. Under QEMU they are reports, held
// to nothing: the requests the kernel sends the daemon vary between identical
// runs. Under UML time travel they are held exactly (uml_runner's cost rows),
// as they are identical between runs and across the four builds.
using DaemonCounts = absl::btree_map<std::string, uint64_t>;

// The texts of the counters files of every daemon a test started
// (dcfs/testonly/cost_counter.h writes "<name> <value>" lines, one file per
// daemon), summed, under the keys daemon_steps, daemon_transactions,
// daemon_durable_transactions, daemon_backing_calls,
// daemon_cache_durable_points and daemon_requests_<OP>. Left out: FORGET and
// BATCH_FORGET, whose grouping the kernel chooses (6 or 8 of them in identical
// runs). A line it does not know is an error: a counter added to the daemon
// must be decided about here, not ignored.
absl::StatusOr<DaemonCounts> SumDaemonCounters(
    const std::vector<std::string> &files);

// "COST-DAEMON key=value ..." in key order: run-qemu.sh reads the line beside
// the COST line.
std::string FormatDaemonCounts(const DaemonCounts &counts);

// The (name, text) of each daemon's counters file in `directory`, in name
// order; not the "<name>.tmp" a daemon writes each new text to before it
// renames it over the file (dcfs/testonly/cost_counter.h). A daemon killed
// between the two leaves its temporary behind, possibly cut short, and one
// that is alive may be about to rename it away: neither is a file to read.
// NotFound if there is no such directory.
absl::StatusOr<std::vector<std::pair<std::string, std::string>>>
ReadDaemonCountersFiles(std::string_view directory);

// What cost_report prints for the counters files (name, text) of the daemons
// of the guest, and never an error: "COST-DAEMON-FILES n=<files>", the
// COST-DAEMON line of the sum of the files that can be read (with `shard_word`,
// the COST line's), and a "COST-DAEMON-UNREADABLE file=<name>" line for each
// that cannot (a reader that caught a writer mid-rewrite): a report is not a
// verdict and must not fail the guest. Empty for no files.
std::string DaemonCountsReport(
    const std::vector<std::pair<std::string, std::string>> &files,
    std::string_view shard_word);

// The verdict line for a guest whose kernel command line says
// `dcfs_counters=required` (a test that boots the checking daemon for its
// counters) when no daemon wrote a counters file (`files` is how many did):
// "TEST dcfs-cost-counters FAIL (...)", else empty. A guest whose daemons
// all failed to write would otherwise print nothing and pass.
std::string_view MissingCountersVerdict(std::string_view cmdline, size_t files);

}  // namespace dcfs
#endif  // TEST_QEMU_COST_LINE_H_
