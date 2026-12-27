// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a dcfs daemon under test did, by its counters file
// (dcfs/testonly/cost_counter.h): the requests it answered and its calls on
// the backing filesystem, read with no timer.
#ifndef TEST_QEMU_GUEST_DAEMON_COSTS_H_
#define TEST_QEMU_GUEST_DAEMON_COSTS_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The counters file of the next daemon this process starts: set in the
// environment the daemon inherits (DCFS_COUNTERS_FILE).
absl::Status CountInto(const std::string &counters);

// A running daemon's counters file, its dcfs mount and its pid: a wait on
// the counters ends with an error when the daemon ends first (testutil
// waitcount FILE PRED -- PID), instead of waiting for counts it will never
// write.
struct DaemonCounters {
  std::string counters;
  std::string mount;
  pid_t pid = 0;
};

// Whether the daemon counts its calls on files (io.*): in the plain build only
// (dcfs/testonly/io_counts.h).
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer) || \
    __has_feature(thread_sanitizer) ||                                     \
    __has_feature(undefined_behavior_sanitizer)
inline constexpr bool kDaemonCounts = false;
#else
inline constexpr bool kDaemonCounts = true;
#endif

// Whether this build is the one that counts are held in: the plain one, and
// not a sanitizer's or the coverage one (russ, 2026-12-20).
absl::StatusOr<bool> CountsAreJudged();

// Waits, with no timer, until every request the daemon has been sent has been
// counted and ended, the work after its reply too (testutil barrier: a STATFS,
// which the kernel never answers from a cache and the single-threaded checking
// daemon ends in request order).
absl::Status Barrier(const DaemonCounters &daemon);

// Waits until the daemon has ended a RELEASE for every OPEN, CREATE and TMPFILE
// and a RELEASEDIR for every OPENDIR it replied since it started (testutil
// waithandles). A close sends its release in the background
// (fs/fuse/file.c: fuse_file_put, sync false; Linux v6.18), and a
// background request may wait in the kernel's background queue while a
// later synchronous one overtakes it (fs/fuse/dev.c: flush_bg_queue), so
// only the daemon's own count says it is done. The caller holds nothing
// open on the mount. An error, at once, if the daemon ends before then.
absl::Status WaitForReleases(const DaemonCounters &daemon);

// Waits until the daemon holds a kernel lookup of no inode but the mount's
// root (testutil waitcount, lookup_nodes less root_lookups equal to 0). The
// last FORGET of a removed object closes the descriptor the daemon kept for
// it (DirCacheFS::Forget), and the backing filesystem then frees it, reading
// the device inside any window open by then. Call it after
// DropCachesQuiesced, before a sample. The caller holds nothing open on the
// mount. An error, at once, if the daemon ends first.
absl::Status WaitForForgets(const DaemonCounters &daemon);

// What the daemon did, by counter: "request.<OP>" (but the barrier's
// STATFS) and kBackingCalls, its calls on the backing filesystem.
using Costs = absl::btree_map<std::string, uint64_t>;
inline constexpr std::string_view kBackingCalls = "backing_calls";

// The costs in the text of a counters file. The daemon writes a line for each
// counter from the start, 0 too: a text without the backing calls or without
// any request, or with a value that is no number, is an error.
absl::StatusOr<Costs> CostsIn(std::string_view text);

// The costs that are not zero, of what the daemon did between two readings. A
// kind that only one of them has is an error: an absent counter is not 0.
absl::StatusOr<Costs> Delta(const Costs &from, const Costs &to);

// The costs of `fn`, those that are not zero. The barrier's STATFS ends each
// reading, and its own backing calls land in the reading after `fn`: a
// third reading, of the barrier alone, measures them, and they are taken off.
absl::StatusOr<Costs> CostsOf(const DaemonCounters &daemon,
                              absl::FunctionRef<absl::Status()> fn);

// Returns once the daemon has read and ended every FORGET the kernel queued
// before the call: kForgetBarriers barriers in a row. A queued FORGET is
// read before a pending request unless the queue's batch has run out, and
// then at most eight requests are read first before the batch is set again
// (fs/fuse/dev.c:fuse_dev_do_read, Linux v6.12 and v7.3-rc7:
// `fiq->forget_batch-- > 0`, set to 16 at -8; it starts at 0). Each barrier
// is one request, read after the one before it has ended, so the ninth is
// read after every FORGET queued before the first.
absl::Status QueuedForgetsRead(const DaemonCounters &daemon);
inline constexpr int kForgetBarriers = 9;

// The same for a daemon that writes no counters, as the build that ships: a
// STATFS of `mountpoint` in the place of each barrier. The kernel never answers
// one itself, and dcfs replies to it after what it read before.
absl::Status ForgetsRead(std::string_view mountpoint);

// The counter `name` in the text of a counters file. An error if it has none.
absl::StatusOr<int64_t> CounterIn(std::string_view text, std::string_view name);

// The daemon's counter `name` (a line of its counters file:
// dcfs/testonly/cost_counter.cc), after a barrier (as CostsOf's, a STATFS).
absl::StatusOr<int64_t> Counter(const DaemonCounters &daemon,
                                std::string_view name);

// The daemon's "lookup_nodes" counter (the nodeids the kernel holds a lookup
// of, the root's included: dcfs/testonly/cost_counter.h), after a barrier.
absl::StatusOr<int64_t> LookupNodes(const DaemonCounters &daemon);

// `costs` without the FORGETs and BATCH_FORGETs ("request.FORGET",
// "request.BATCH_FORGET"): the kernel letting go of nodeids, which the FUSE
// interface cannot order against a barrier, so one may fall in any window
// unless the window follows a WaitForForgets. The one rule for judging whether
// a window's costs include a request someone made.
Costs WithoutForgets(Costs costs);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_COSTS_H_
