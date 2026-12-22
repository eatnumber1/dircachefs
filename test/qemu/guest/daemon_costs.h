// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a dcfs daemon under test did, by its counters file
// (dcfs/testonly/cost_counter.h): the requests it answered and its calls on
// the backing filesystem, read with no timer.
#ifndef TEST_QEMU_GUEST_DAEMON_COSTS_H_
#define TEST_QEMU_GUEST_DAEMON_COSTS_H_

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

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

// Waits until the daemon has ended a RELEASE for every OPEN and CREATE and
// a RELEASEDIR for every OPENDIR it replied since it started (testutil
// waithandles). A close sends its release in the background
// (fs/fuse/file.c: fuse_file_put, sync false; Linux v6.18), and a
// background request may wait in the kernel's background queue while a
// later synchronous one overtakes it (fs/fuse/dev.c: flush_bg_queue), so
// only the daemon's own count says it is done. The caller holds nothing
// open on the mount. An error, at once, if the daemon ends before then.
absl::Status WaitForReleases(const DaemonCounters &daemon);

// Waits until the daemon holds a kernel lookup of no inode but the mount's
// root (testutil waitcount, lookup_nodes less root_lookups equal to 0). The
// last FORGET of an object that was removed closes the descriptor the daemon
// kept for it (DirCacheFS::Forget), which lets the backing filesystem free
// the object and read its metadata: reads that fall in whatever window is
// open when the FORGET is handled. After DropCachesQuiesced the kernel sends
// the FORGETs of everything it holds, and this is the wait for the daemon to
// have handled them all; the counters are written after a request ends, so
// the closes are done. The caller holds nothing open on the mount and has no
// subvolume or other mount below it that pins an inode. An error, at once,
// if the daemon ends first.
absl::Status WaitForForgets(const DaemonCounters &daemon);

// What the daemon did, by counter: "request.<OP>" (but the barrier's
// STATFS) and kBackingCalls, its calls on the backing filesystem.
using Costs = std::map<std::string, uint64_t, std::less<>>;
inline constexpr std::string_view kBackingCalls = "backing_calls";

// The costs of `fn`, those that are not zero. The barrier's STATFS ends each
// reading, and its own backing calls land in the reading after `fn`: a
// third reading, of the barrier alone, measures them, and they are taken off.
absl::StatusOr<Costs> CostsOf(const DaemonCounters &daemon,
                              absl::FunctionRef<absl::Status()> fn);

// `costs` without the FORGETs and BATCH_FORGETs ("request.FORGET",
// "request.BATCH_FORGET"): the kernel letting go of nodeids, which the FUSE
// interface cannot order against a barrier, so one may fall in any window
// unless the window follows a WaitForForgets. The one rule for judging whether
// a window's costs include a request someone made.
Costs WithoutForgets(Costs costs);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DAEMON_COSTS_H_
