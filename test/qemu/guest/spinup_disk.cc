// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/spinup_disk.h"

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
#include <sys/mount.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {
namespace {

// /sys/block/<disk>/stat (Documentation/block/stat.rst): the fields of reads,
// writes, discards and flushes completed, and how many fields it has.
constexpr size_t kStatReads = 0;
constexpr size_t kStatWrites = 4;
constexpr size_t kStatDiscards = 11;
constexpr size_t kStatFlushes = 15;
constexpr size_t kStatFields = 17;

}  // namespace

absl::Status BackingDisk::Open() {
  ASSIGN_OR_RETURN(std::string device, syscalls::realpath(device_));
  name_ = device.substr(device.rfind('/') + 1);
  return absl::OkStatus();
}

Observed BackingDisk::Count(std::string_view name, Kind kind, End end,
                            const Seen &seen, std::string costs) const {
  return CountWindow(name, kind, end, seen, std::move(costs), sync_control_,
                     unmount_control_);
}

absl::Status BackingDisk::Mount() {
  uint64_t flags = 0;
  if (atime_ == "noatime") flags |= MS_NOATIME;
  if (atime_ == "lazytime") flags |= MS_LAZYTIME;
  // The timers and threads that would act at a time of their own: see the
  // header. (sync_point_cost_test.cc mounts ext4 the same way.)
  std::string data;
  if (fs_ == "ext4") {
    data = "noinit_itable,no_prefetch_block_bitmaps,commit=3600";
  } else if (fs_ == "btrfs") {
    // nodiscard: since Linux 6.2 btrfs discards asynchronously whenever the
    // device can (fs/btrfs/super.c), on a delayed work of its own.
    data = "commit=300,nodiscard";
  }
  absl::Status mounted = BackingMount(device_.c_str(), dir_, fs_.c_str(), flags,
                                      data.empty() ? nullptr : data.c_str());
  if (!mounted.ok() && fs_ == "ext4") {
    // Without a journal ext4 refuses commit=.
    data = "noinit_itable,no_prefetch_block_bitmaps";
    mounted =
        BackingMount(device_.c_str(), dir_, fs_.c_str(), flags, data.c_str());
  }
  RETURN_IF_ERROR(mounted);
  // ext4 and xfs default to no discard: asserted, not assumed.
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  ASSIGN_OR_RETURN(std::string discard, DiscardOptionInEffect(mountinfo, dir_));
  if (!discard.empty()) {
    return InternalErrorBuilder() << "the backing " << fs_
                                  << " is mounted with the option `" << discard
                                  << "`: a discard is a request on the disk "
                                     "made on the filesystem's own "
                                     "clock, in a window of its choosing";
  }
  mounted_ = true;
  expect_clean_ = false;
  return absl::OkStatus();
}

// What a system shutdown does to the backing: unmount it.
absl::Status BackingDisk::Unmount() {
  RETURN_IF_ERROR(BackingUmount2(dir_, 0));
  mounted_ = false;
  expect_clean_ = false;
  return absl::OkStatus();
}

// Mounts the backing again and settles what the mount itself leaves to do, so
// that the next window starts clean.
absl::Status BackingDisk::Remount() {
  RETURN_IF_ERROR(Mount());
  RETURN_IF_ERROR(Quiesce());
  RETURN_IF_ERROR(Quiesce());
  expect_clean_ = true;
  return absl::OkStatus();
}

// Flushes the backing disk's buffers (the header says why: a UML kernel has
// no SMP, so drop_caches leaves its buffer-head LRU, ext4's inode table block
// among it; BLKFLSBUF drops it on both platforms). The ioctl also syncs the
// filesystem, so it comes before the drops, and never in a window's action or
// in a window that starts with the backing not quiet, where that sync would
// move or add what the window counts. A window's start checks its cost
// (FlushBuffersAtStart).
absl::Status BackingDisk::FlushBuffers() {
  ASSIGN_OR_RETURN(FileDescriptor disk,
                   BackingOpenat(DirFd::kCwd, device_, O_RDONLY));
  return BackingIoctl<BLKFLSBUF>(disk, 0).status();
}

// A window's start flush, which must cost what it costs a clean backing: the
// start quiescence left the backing clean, so any difference was dirtied in
// the gap (a late background RELEASE of a backing descriptor freeing an
// unlinked inode; an inactivation left by the last window) and written by the
// flush's sync, counted in no window. An error, not a wait.
absl::Status BackingDisk::FlushBuffersAtStart() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(FlushBuffers());
  ASSIGN_OR_RETURN(Seen after, Read());
  std::string problem = CheckFlushCost(Minus(after, before), flush_control_);
  if (!problem.empty()) return InternalErrorBuilder() << problem;
  return absl::OkStatus();
}

absl::StatusOr<Seen> BackingDisk::Read() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                         "/sys/block/", name_, "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  Seen seen;
  if (fields.size() < kStatFields ||
      !absl::SimpleAtoi(fields[kStatReads], &seen.reads) ||
      !absl::SimpleAtoi(fields[kStatWrites], &seen.writes) ||
      !absl::SimpleAtoi(fields[kStatDiscards], &seen.discards) ||
      !absl::SimpleAtoi(fields[kStatFlushes], &seen.flushes)) {
    return InternalErrorBuilder() << "unreadable stat: " << text;
  }
  return seen;
}

// The backing filesystem's own pending work, finished: syncfs returns when
// writeback and the journal commit (or xfs's log force, or btrfs's
// transaction) are on the device; a freeze and thaw also finish what the
// filesystem defers (xfs's inode inactivation and log covering), and a syncfs
// after them writes what the thaw dirtied. No request may be in flight
// afterwards and the counters must not move between two readings around that
// check: an error otherwise, never a wait.
absl::Status BackingDisk::Quiesce() {
  if (mounted_) {
    ASSIGN_OR_RETURN(FileDescriptor dir,
                     BackingOpenat(DirFd::kCwd, dir_, O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingSyncfs(dir));
    // ext4, xfs and btrfs all freeze, and this runs as root: a failed freeze
    // or thaw is an error, not a quiescence that skipped its second half.
    RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(dir, 0).status());
    RETURN_IF_ERROR(BackingIoctl<FITHAW>(dir, 0).status());
    RETURN_IF_ERROR(BackingSyncfs(dir));
  }
  ASSIGN_OR_RETURN(Seen first, Read());
  ASSIGN_OR_RETURN(
      std::string inflight,
      ReadFileToString(absl::StrCat("/sys/block/", name_, "/inflight")));
  ASSIGN_OR_RETURN(Seen second, Read());
  std::vector<std::string_view> counts =
      absl::StrSplit(inflight, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  if (counts.size() != 2 || counts[0] != "0" || counts[1] != "0" ||
      first != second) {
    return InternalErrorBuilder()
           << "the backing disk is not quiet: inflight '" << inflight
           << "', before " << first.Words() << ", after " << second.Words();
  }
  return absl::OkStatus();
}

// A window's start quiescence. If the last window left the backing clean it
// must cost what a quiescence of a clean filesystem costs: more means work the
// last window's end did not finish, which no window would count.
absl::Status BackingDisk::StartQuiesce() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(Quiesce());
  ASSIGN_OR_RETURN(Seen after, Read());
  Seen cost = Minus(after, before);
  if (expect_clean_ && cost != sync_control_) {
    return InternalErrorBuilder()
           << "the quiescence before a window cost " << cost.Words()
           << " where a clean filesystem's costs " << sync_control_.Words()
           << ": deferred work was left over and counted in no window";
  }
  return absl::OkStatus();
}

// A window's closing quiescence is done again: the second must cost exactly
// what a clean filesystem's does, which proves the first left nothing and that
// the control subtracts additively.
absl::Status BackingDisk::CheckClean() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(Quiesce());
  ASSIGN_OR_RETURN(Seen after, Read());
  Seen cost = Minus(after, before);
  if (cost != sync_control_) {
    return InternalErrorBuilder()
           << "the backing was not clean after a window's closing quiescence: "
              "another cost "
           << cost.Words() << " where a clean filesystem's costs "
           << sync_control_.Words();
  }
  expect_clean_ = true;
  return absl::OkStatus();
}

// What a quiescence of a clean backing costs, and what its unmount costs,
// each measured twice, which must agree.
absl::Status BackingDisk::MeasureControls() {
  RETURN_IF_ERROR(Quiesce());
  std::array<Seen, 2> costs;
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(Quiesce());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
  }
  if (costs[0] != costs[1]) {
    return InternalErrorBuilder()
           << "two quiescences of a clean backing cost " << costs[0].Words()
           << " and " << costs[1].Words();
  }
  sync_control_ = costs[0];
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(FlushBuffers());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
  }
  if (costs[0] != costs[1]) {
    return InternalErrorBuilder()
           << "two flushes of a clean backing's buffers cost "
           << costs[0].Words() << " and " << costs[1].Words();
  }
  flush_control_ = costs[0];
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(Unmount());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
    RETURN_IF_ERROR(Remount());
  }
  if (costs[0] != costs[1]) {
    return InternalErrorBuilder()
           << "two unmounts of a clean backing cost " << costs[0].Words()
           << " and " << costs[1].Words();
  }
  unmount_control_ = costs[0];
  absl::PrintF("SPINUP-CONTROL quiescence %s | flush %s | unmount %s\n",
               sync_control_.Words().c_str(), flush_control_.Words().c_str(),
               unmount_control_.Words().c_str());
  return absl::OkStatus();
}

}  // namespace dcfs
