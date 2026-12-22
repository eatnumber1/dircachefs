// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_COST_ATTRIBUTION_H_
#define TEST_QEMU_COST_ATTRIBUTION_H_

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

using CostLayout = absl::flat_hash_map<std::string, uint32_t>;

// Member byte offsets and enum values from the running kernel's BTF v1
// (vmlinux's: the guest kernels have every driver built in).
absl::StatusOr<CostLayout> ReadLayout(std::string_view btf);

// How a tail page of a compound page names its head, as the running kernel's
// struct page has it: where the word is and whether it is a mask (Linux 7.x,
// head = page & word) or a pointer plus one (Linux 6.x, head = word - 1).
struct PageHead {
  uint32_t offset = 0;
  bool mask = false;
};

// The encoding of `layout`'s kernel, from the BTF field it has (compound_head:
// pointer; compound_info: 7.x), sizeof(struct page) ("sizeof.page") and
// whether CONFIG_HUGETLB_PAGE_OPTIMIZE_VMEMMAP is built in. Never guessed from
// a value. A kernel whose compound_info is not the mask form, and one with
// neither field, are errors.
absl::StatusOr<PageHead> ChoosePageHead(const CostLayout &layout,
                                        bool hugetlb_vmemmap_optimized);

struct Attribution {
  uint64_t raw_bytes = 0;
  uint64_t excluded_bytes = 0;
  // Per-file sums: device, inode, generation, exclusion class, bytes.
  // Shared filesystem metadata remains in raw_bytes, never excluded.
  std::string ledger;
  struct ReadCounts {
    uint64_t bytes = 0;
    uint64_t count = 0;
  };
  absl::flat_hash_map<std::string, ReadCounts> reads;
};

// Empty identity is the residual raw I/O without a regular-file attribution.
void AddReadBio(Attribution &result, std::string_view file, uint64_t bytes,
                uint64_t count);

// The syscall (VFS) meter's totals: the read and write calls a cgroup's
// processes issued and the bytes those calls returned, not asked for.
struct VfsCounts {
  uint64_t reads = 0;
  uint64_t read_bytes = 0;
  uint64_t writes = 0;
  uint64_t write_bytes = 0;
};

// Fail closed: a partial attribution must never reduce a budget counter.
absl::Status CheckProbeProfile(std::string_view profile);
absl::Status ReconcileWrites(const Attribution &result, uint64_t counted);

// Documentation/admin-guide/iostats.rst: completed plus merged requests,
// sectors and flushes, never elapsed times or discards.
using DiskCounts = std::array<uint64_t, 5>;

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
// the daemon's cgroup io.stat sums (reads, writes and bytes) less `excluded`
// write bytes, and the VFS meter's syscall counts and returned bytes. An
// absent meter (attribution off) prints `?` for its four keys, not 0, so a
// missing meter does not read as a measured "no I/O".
std::string FormatCostLine(uint64_t usage,
                           absl::optional_ref<const DiskCounts> counts,
                           const absl::flat_hash_map<std::string, uint64_t> &io,
                           uint64_t excluded,
                           absl::optional_ref<const VfsCounts> vfs);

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

// The VFS meter's per-file rows (the text ReadVfsCounts reads), summed by the
// file's name: daemon_vfs_{read,write}_{calls,bytes}.<name>, the read and write
// syscalls the daemon issued to it and the bytes they returned. Rows of a
// file system with no block device (device major 0: /proc, whose byte counts
// move by a byte or two between identical runs, /sys, and the guest's RAM)
// are left out. A character of a name that cannot be in a key is `_`.
absl::StatusOr<DaemonCounts> SumVfsFiles(std::string_view vfs_file);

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
std::string MissingCountersVerdict(std::string_view cmdline, size_t files);

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger);
absl::StatusOr<VfsCounts> ReadVfsCounts(std::string_view vfs);
absl::Status CheckAggregationErrors(uint64_t errors);

}  // namespace dcfs
#endif  // TEST_QEMU_COST_ATTRIBUTION_H_
