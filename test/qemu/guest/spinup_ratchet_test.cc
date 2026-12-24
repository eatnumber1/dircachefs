// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spin-up ratchet (russ, 2026-12-22: "we should be optimizing on
// minimizing spinups"): one fixed scenario of user actions over a dcfs mount
// whose backing filesystem is a disk of its own, cut into named WINDOWS. A
// window is ASLEEP-ELIGIBLE when the user's action in it is metadata-only or
// nothing, so that the disk could stay asleep if dcfs were perfect, and AWAKE
// when the user's own data I/O needs the disk. What is counted is whether the
// backing device saw any request in an asleep-eligible window: reads, writes,
// flushes or discards, from /sys/block/<disk>/stat. The table
// test/qemu/spinup_ratchet.txt has one row for each kind of request of each
// spinning window, for each platform, filesystem and backing atime option; the
// test requires it EXACTLY (the counts of a UML guest in virtual time; for a
// guest that runs in real time, whose requests merge as their timing falls,
// only whether a kind is present, so a row of it has the nominal count 1), so
// a regression fails and an improvement must lower the table in the same
// change. The arithmetic and the judging are in spinup_ratchet_judge.h, tested
// once on the host.
//
// What makes a window's verdict independent of the clock and of load:
//   * Its start is a quiescence: syncfs of the backing, freeze and thaw (which
//     finish what a filesystem defers: xfs's inode inactivation and log
//     covering, a journal commit, btrfs's transaction), then a syncfs again
//     (the thaw leaves ext4's superblock dirty), then the backing disk's
//     buffers are flushed (BLKFLSBUF) and the kernel's page cache and buffers
//     are dropped (drop_caches 1) so that a backing call that needs data the
//     daemon's own cache lacks must read the device. The flush is for a UML
//     guest, whose kernel has no SMP: there drop_caches leaves the buffer heads
//     of a CPU's last-used metadata blocks (ext4's inode table block) cached
//     (see FlushBuffers); the flush syncs the filesystem, so its cost must
//     equal a flush of a clean backing (measured with the controls) or the
//     window refuses to start: what was dirtied in the gap would be written
//     there and counted in no window. A window that starts with the backing
//     not quiet, and
//     the forget window's own drop, leave it out: BLKFLSBUF syncs the
//     filesystem, which would move or add what the window counts. The kernel's
//     inodes and dentries stay, as in a real run, and so do the dcfs inodes
//     (no FORGET): "the kernel forgets" is a window of its own (drop_caches 3,
//     then the daemon's lookup_nodes settles: an event of its counters file,
//     not a wait for a time). With no daemon running the caches go whole.
//   * Its end is the same quiescence, so that what dcfs left dirty on the
//     backing is written now and counted in the window that made it (it would
//     be written when the kernel's writeback fires), and then a second one,
//     whose cost must equal the control's exactly: that proves the state was
//     clean after the first, and that the control is additive. The start of the
//     next window asserts the same of its own quiescence, so that no deferred
//     work is done between two windows and counted in neither.
//   * A quiescence of a quiet filesystem costs something (ext4: a write and a
//     flush; xfs: log records of the freeze), and the unmount of one writes its
//     superblocks: both are measured twice on this very filesystem before the
//     scenario (the controls), must agree, and every window is counted over
//     them. The blind spot that remains: something dcfs dirtied that the
//     control's own write also writes (ext4's superblock) reads as part of the
//     control.
//   * No kernel timer can fire inside the run on a guest in real time. The
//     quiet kernel (guest/init, pinned below) has periodic writeback off and
//     an expiry of a day; ext4 is mounted with a journal commit interval of an
//     hour (commit=3600) and without its background threads (inode table
//     zeroing, bitmap prefetch); btrfs with a commit interval of 300 s, the
//     most its mount accepts without a warning; and xfs's log worker
//     (fs.xfs.xfssyncd_centisecs) and block garbage collection
//     (fs.xfs.speculative_prealloc_lifetime) are set to their largest, which
//     the first freeze and thaw arms (a worker already queued would fire at the
//     old interval, and the freeze cancels it). The run takes seconds. In a
//     UML guest with time travel nothing is real time: virtual time advances
//     only as the guest's events (disk requests) and the scenario's own clock
//     steps say, so no timer comes due unless the scenario's events cover
//     it; the clock lines of the output show how far monotonic time moved.
//   * No discard is issued on a filesystem's own clock. A discard is a device
//     request, and the filesystem decides when: btrfs has discarded
//     asynchronously since Linux 6.2 whenever the device can discard (no
//     mount option needed; fs/btrfs/super.c), the extents a burst's unlinks
//     free becoming eligible after 120 s and an emptied block group after
//     10 s (fs/btrfs/discard.c), on a delayed work of its own; both QEMU's
//     virtio-blk and UML's ubd can discard. A slowed run could then see a
//     discard in an asleep window and fail by the host's load. So btrfs is
//     mounted with nodiscard, and every mount of the backing is asserted from
//     /proc/self/mountinfo to have no discard option in effect (ext4 and xfs
//     default to none; asserted, not assumed).
//   * "Idle a day" is an event: the real-time clock is set forward with
//     `date -s`, never waited for. That moves no jiffies, so the kernel's own
//     expiry (vm.dirty_expire_centisecs, lazytime's 12 hours) never comes into
//     it; what the step exercises are dcfs's CLOCK_REALTIME decisions (a sync
//     point due, a row older than the expiry) and, under lazytime, the
//     end-of-window sync that writes the dirty times out.
//   * The tree is walked in sorted order (ListDirectory sorts), breadth first.
//     In a UML guest with time travel the file systems are made from images
//     whose UUID, and for ext4 hash seed and creation time, the runner pins
//     (test/qemu/seeded_uuid.cc, uml_images.cc); what mkfs itself chooses
//     for xfs and btrfs (inode generations, timestamps) is not pinned, and
//     five runs per target still gave the same counts. A QEMU guest pins none
//     of that and compares kinds only.
//   * Both platforms see cold reads (a check before the scenario requires it,
//     and prints how many: an inode's stat 4 reads on ext4 in both, a directory
//     walk 6 in both). Before the flush above, a UML guest's ext4 recovery
//     (34 backing calls) read 0 where QEMU's read 4: the cause is traced in
//     docs/plan/followups/F3044.tsv (the same stat after drop_caches read 0
//     in UML and 4 in QEMU; after BLKFLSBUF, 4 in both).
// A window that sends requests to the daemon ends with testutil's barrier (a
// STATFS, which the daemon ends in request order), so that the daemon's
// after-reply work is inside the window.
//
// WHAT THE RATCHET DOES NOT GUARD (a reader's list):
//   1. A rise in the count of a kind a qemu row already has: a qemu row says
//      only that the kind is present. (uml-tt's exact rows cover writes and
//      flushes.)
//   2. More reads in a window that already reads where a block layer merges
//      them: the reads of uml-tt are a lower bound of what a disk sees.
//   3. A dirtying by dcfs written in the same request as the control's own
//      write (ext4's superblock, perhaps a journal block merged into the
//      control's commit): it reads as part of the control.
//   4. Awake windows: they are shown, never judged.
//   5. Kernel expiries driven by jiffies (lazytime's 12 hours, dirty_expire):
//      never exercised; only dcfs's own CLOCK_REALTIME decisions are.
//   6. Layout: not pinned on QEMU; mkfs's inode generations and timestamps for
//      xfs and btrfs are not pinned on uml-tt.
//   7. Kernels, filesystems and devices other than those tested.
//   8. The power-cut window's start uses plain drop_caches, with no
//      BLKFLSBUF (it would sync what the window counts): on a UML guest the
//      buffer-head LRU keeps what it holds there, so UML and QEMU can differ
//      in the reads of that window.

#include <bits/time.h>
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
// include-cleaner looks for SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

using Action = absl::FunctionRef<absl::Status()>;

constexpr std::string_view kBackingDir = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kTable = "/test/data/spinup_ratchet.txt";
constexpr std::string_view kDropCaches = "/proc/sys/vm/drop_caches";
constexpr std::string_view kCounters = "/tmp/ratchet.counters";
// xfs's timers (Documentation/admin-guide/xfs.rst), set to their largest.
constexpr std::string_view kXfsLogWorker =
    "/proc/sys/fs/xfs/xfssyncd_centisecs";
constexpr std::string_view kXfsLogWorkerMax = "720000";
constexpr std::string_view kXfsBlockGc =
    "/proc/sys/fs/xfs/speculative_prealloc_lifetime";
constexpr std::string_view kXfsBlockGcMax = "86400";
// A day and an hour: past the quiet kernel's expiry of a day
// (vm.dirty_expire_centisecs) and the 12 hours of lazytime and of dirtytime.
constexpr int64_t kSecondsPerHour = 3600;
constexpr int64_t kIdleStepSeconds = 25 * kSecondsPerHour;
// The populated tree: directories, files in each, files of the bursts.
constexpr int kDirs = 4;
constexpr int kFilesPerDir = 10;
constexpr int kSubFiles = 3;
constexpr int kBurstFiles = 24;
constexpr int kSmallBurstFiles = 8;
constexpr size_t kFileBytes = 4096;
// A burst treats its files in groups of four: one is chmodded, one renamed,
// one unlinked, one given an xattr.
constexpr size_t kGroup = 4;
constexpr size_t kChmodAt = 0;
constexpr size_t kRenameAt = 1;
constexpr size_t kUnlinkAt = 2;
constexpr size_t kXattrAt = 3;
constexpr mode_t kPrivateMode = 0600;
// The most bytes of xattr names a walk asks for.
constexpr size_t kListBytes = 512;
// /sys/block/<disk>/stat (Documentation/block/stat.rst): the fields of reads,
// writes, discards and flushes completed, and how many fields it has.
constexpr size_t kStatReads = 0;
constexpr size_t kStatWrites = 4;
constexpr size_t kStatDiscards = 11;
constexpr size_t kStatFlushes = 15;
constexpr size_t kStatFields = 17;
// How many lines of the daemon's own log a window shows, and how wide.
constexpr size_t kLogLines = 4;
constexpr size_t kLogWidth = 120;

// The value of the test's command-line word --NAME=VALUE.
std::string Option(std::string_view name, std::string_view otherwise) {
  std::string text = ReadFileToString("/proc/self/cmdline").value_or("");
  std::string prefix = absl::StrCat("--", name, "=");
  for (std::string_view word : absl::StrSplit(text, '\0')) {
    if (word.starts_with(prefix)) {
      return std::string(word.substr(prefix.size()));
    }
  }
  return std::string(otherwise);
}

// A user's `ls -lR`: readdir, lstat and listxattr of every entry, readlink of
// a symlink. No file's data is read. Breadth first, each directory's names in
// sorted order (ListDirectory sorts them).
absl::Status Walk(std::string_view root) {
  std::vector<std::string> pending = {std::string(root)};
  for (size_t at = 0; at < pending.size(); ++at) {
    std::string dir = pending[at];
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(dir, "/", name);
      ASSIGN_OR_RETURN(struct stat st,
                       BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW));
      std::array<char, kListBytes> list{};
      if (S_ISLNK(st.st_mode)) {
        RETURN_IF_ERROR(
            BackingReadlinkat(DirFd::Cwd(), path, list.data(), list.size())
                .status());
        continue;
      }
      RETURN_IF_ERROR(
          BackingListxattr(path, list.data(), list.size()).status());
      if (S_ISDIR(st.st_mode)) pending.push_back(std::move(path));
    }
  }
  return absl::OkStatus();
}

// The user's writes through the mount: create and fill files, chmod some,
// rename some, unlink some, set an xattr on some.
absl::Status Burst(std::string_view prefix, int files) {
  std::string dir = absl::StrCat(kMnt, "/d0");
  std::string content(kFileBytes, 'b');
  std::vector<std::string> made;
  for (int index = 0; index < files; ++index) {
    made.push_back(absl::StrCat(dir, "/", prefix, index));
    RETURN_IF_ERROR(WriteFile(made.back(), content));
  }
  constexpr std::string_view kXattr = "user.ratchet";
  constexpr std::array<uint8_t, 1> kValue = {'1'};
  for (size_t at = 0; at + kGroup <= made.size(); at += kGroup) {
    RETURN_IF_ERROR(
        BackingFchmodat(DirFd::Cwd(), made[at + kChmodAt], kPrivateMode, 0));
    std::string renamed = absl::StrCat(made[at + kRenameAt], "r");
    RETURN_IF_ERROR(BackingRenameat2(DirFd::Cwd(), made[at + kRenameAt],
                                     DirFd::Cwd(), renamed, 0));
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), made[at + kUnlinkAt], 0));
    RETURN_IF_ERROR(BackingSetxattr(made[at + kXattrAt], kXattr, kValue, 0));
  }
  return absl::OkStatus();
}

// The backing tree dcfs is started over: directories of files, a subdirectory,
// a symlink and an xattr each.
absl::Status Populate() {
  std::string content(kFileBytes, 'p');
  constexpr std::array<uint8_t, 1> kValue = {'p'};
  for (int dir = 0; dir < kDirs; ++dir) {
    std::string path = absl::StrCat(kBackingDir, "/d", dir);
    RETURN_IF_ERROR(Mkdir(path));
    for (int file = 0; file < kFilesPerDir; ++file) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(path, "/f", file), content));
    }
    RETURN_IF_ERROR(BackingSetxattr(absl::StrCat(path, "/f1"), "user.populated",
                                    kValue, 0));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(path, "/sub")));
    for (int file = 0; file < kSubFiles; ++file) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(path, "/sub/s", file), content));
    }
    RETURN_IF_ERROR(
        BackingSymlinkat("f0", DirFd::Cwd(), absl::StrCat(path, "/link")));
  }
  return absl::OkStatus();
}

// A day and an hour on, by the real-time clock: set, never waited for.
absl::Status StepClock() {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_REALTIME));
  return RunCommand(
      {"/bin/date", "-s", absl::StrCat("@", now.tv_sec + kIdleStepSeconds)});
}

absl::Status UnmountDcfs() {
  return RunCommand({"/bin/umount", std::string(kMnt)});
}

// A line that says how far the guest's clocks have gone: what shows that no
// real time passes in a guest with time travel while it idles.
absl::Status SayClocks(std::string_view when) {
  ASSIGN_OR_RETURN(struct timespec mono,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(struct timespec boot,
                   syscalls::clock_gettime(CLOCK_BOOTTIME));
  ASSIGN_OR_RETURN(struct timespec real,
                   syscalls::clock_gettime(CLOCK_REALTIME));
  std::printf(
      "SPINUP-CLOCK %s monotonic %lld.%09ld boottime %lld.%09ld "
      "realtime %lld\n",
      std::string(when).c_str(), static_cast<long long>(mono.tv_sec),
      mono.tv_nsec, static_cast<long long>(boot.tv_sec), boot.tv_nsec,
      static_cast<long long>(real.tv_sec));
  return absl::OkStatus();
}

// A sysctl set for the run and put back after it.
class SysctlPin {
 public:
  static absl::StatusOr<SysctlPin> Set(std::string_view path,
                                       std::string_view value) {
    ASSIGN_OR_RETURN(std::string before, ReadFileToString(path));
    RETURN_IF_ERROR(WriteStringToFile(path, value));
    return SysctlPin(std::string(path), std::move(before));
  }
  SysctlPin(SysctlPin &&other) noexcept
      : path_(std::exchange(other.path_, "")),
        before_(std::move(other.before_)) {}
  SysctlPin &operator=(SysctlPin &&) = delete;
  SysctlPin(const SysctlPin &) = delete;
  SysctlPin &operator=(const SysctlPin &) = delete;
  ~SysctlPin() {
    if (path_.empty()) return;
    absl::Status put_back = WriteStringToFile(path_, before_);
    LOG_IF(WARNING, !put_back.ok())
        << "putting back " << path_ << ": " << put_back;
  }

 private:
  SysctlPin(std::string path, std::string before)
      : path_(std::move(path)), before_(std::move(before)) {}
  std::string path_;
  std::string before_;
};

// What the daemon's log says since byte `from`, without what every start says:
// the cause of what the daemon did.
std::string LogLines(const DcfsMount *mount, size_t from) {
  if (mount == nullptr) return "";
  std::string log = mount->Log().value_or("");
  log = log.substr(std::min(from, log.size()));
  std::vector<std::string> said;
  for (std::string_view line : absl::StrSplit(log, '\n', absl::SkipEmpty())) {
    size_t at = line.find("] ");
    if (at != std::string_view::npos) line.remove_prefix(at + 2);
    if (line.starts_with("dcfs ") || line.starts_with("cache database") ||
        line.starts_with("invariant checks") || line.starts_with("vm.dirty")) {
      continue;
    }
    if (said.size() < kLogLines) said.emplace_back(line.substr(0, kLogWidth));
  }
  if (said.empty()) return "";
  return absl::StrCat(" log[", absl::StrJoin(said, "; "), "]");
}

std::string CostWords(const Costs &made) {
  std::string words;
  for (const auto &[what, count] : made) {
    absl::StrAppend(&words, words.empty() ? "" : " ", what, "=", count);
  }
  return words;
}

// Drops the kernel's caches: the page cache and buffers (drop_caches 1), and
// with `whole` the inodes and dentries too (3).
absl::Status DropCaches(bool whole) {
  return WriteStringToFile(kDropCaches, whole ? "3" : "1");
}

class Scenario {
 public:
  Scenario(std::string fs, std::string atime, std::string device)
      : fs_(std::move(fs)),
        atime_(std::move(atime)),
        device_(std::move(device)) {}

  absl::Status Run();
  const std::vector<Observed> &Results() const { return results_; }
  const std::string &Fs() const { return fs_; }
  const std::string &Atime() const { return atime_; }
  // "uml-tt" (a UML guest in virtual time), "uml" or "qemu": by the kernel's
  // command line and the disk's name (ubd under UML, vd under virtio-blk).
  std::string Platform() const {
    std::string cmdline = ReadFileToString("/proc/cmdline").value_or("");
    if (absl::StrContains(cmdline, "time-travel=")) return "uml-tt";
    return disk_.starts_with("ubd") ? "uml" : "qemu";
  }

 private:
  absl::Status MountBacking();
  absl::Status UnmountBacking();
  absl::Status RemountBacking();
  absl::StatusOr<Seen> Read();
  absl::Status FlushBuffers();
  absl::Status FlushBuffersAtStart();
  absl::Status Quiesce();
  absl::Status StartQuiesce();
  absl::Status CheckClean();
  absl::Status MeasureControls();
  absl::Status CheckColdReads();
  absl::Status Window(std::string_view name, Kind kind, Action action,
                      bool daemon_requests = false, End end = End::kSync,
                      bool quiet_start = true);
  absl::Status Record(std::string_view name, Kind kind, End end,
                      const Seen &seen, std::string costs);
  absl::Status StartDaemon();
  absl::Status Barrier();
  absl::Status Forget();
  absl::Status StopByTerm();
  absl::Status MapAFile();
  absl::Status WriteHoldingTheRelease();
  absl::Status UmountDroppingTheRelease();
  std::string Name(std::string_view what) {
    return absl::StrFormat("w%02d-%s", ++number_, what);
  }

  std::string fs_;
  std::string atime_;
  std::string device_;  // the backing disk's node (/dev/vdc)
  std::string disk_;    // its kernel name (vdc, ubdc)
  std::unique_ptr<DcfsMount> mount_;
  void *mapping_ = nullptr;  // MapAFile's.
  // WriteHoldingTheRelease's: the one queues a closed file's last reference.
  std::pair<FileDescriptor, FileDescriptor> in_flight_;
  DaemonCounters daemon_;
  std::vector<Observed> results_;
  int number_ = 0;
  bool backing_mounted_ = false;
  // Whether the backing was left clean by the last window's end, so that the
  // next window's start quiescence must cost what a control does.
  bool expect_clean_ = false;
  std::string cache_db_ = "/tmp/ratchet-cache/dcfs.db";
  std::string start_note_;
  Seen sync_control_;
  Seen flush_control_;
  Seen unmount_control_;
};

absl::Status Scenario::MountBacking() {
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
  RETURN_IF_ERROR(BackingMount(device_.c_str(), kBackingDir, fs_.c_str(), flags,
                               data.empty() ? nullptr : data.c_str()));
  // ext4 and xfs default to no discard: asserted, not assumed.
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  ASSIGN_OR_RETURN(std::string discard,
                   DiscardOptionInEffect(mountinfo, kBackingDir));
  if (!discard.empty()) {
    return absl::InternalError(absl::StrCat(
        "the backing ", fs_, " is mounted with the option `", discard,
        "`: a discard is a request on the disk made on the filesystem's own "
        "clock, in a window of its choosing"));
  }
  backing_mounted_ = true;
  expect_clean_ = false;
  return absl::OkStatus();
}

// What a system shutdown does to the backing: unmount it.
absl::Status Scenario::UnmountBacking() {
  RETURN_IF_ERROR(BackingUmount2(kBackingDir, 0));
  backing_mounted_ = false;
  expect_clean_ = false;
  return absl::OkStatus();
}

// Mounts the backing again and settles what the mount itself leaves to do, so
// that the next window starts clean.
absl::Status Scenario::RemountBacking() {
  RETURN_IF_ERROR(MountBacking());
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
absl::Status Scenario::FlushBuffers() {
  ASSIGN_OR_RETURN(FileDescriptor disk,
                   BackingOpenat(DirFd::Cwd(), device_, O_RDONLY));
  return BackingIoctl<BLKFLSBUF>(disk, 0).status();
}

// A window's start flush, which must cost what it costs a clean backing: the
// start quiescence left the backing clean, so any difference was dirtied in
// the gap (a late background RELEASE of a backing descriptor freeing an
// unlinked inode; an inactivation left by the last window) and written by the
// flush's sync, counted in no window. An error, not a wait.
absl::Status Scenario::FlushBuffersAtStart() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(FlushBuffers());
  ASSIGN_OR_RETURN(Seen after, Read());
  std::string problem = CheckFlushCost(Minus(after, before), flush_control_);
  if (!problem.empty()) return absl::InternalError(problem);
  return absl::OkStatus();
}

absl::StatusOr<Seen> Scenario::Read() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                         "/sys/block/", disk_, "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  Seen seen;
  if (fields.size() < kStatFields ||
      !absl::SimpleAtoi(fields[kStatReads], &seen.reads) ||
      !absl::SimpleAtoi(fields[kStatWrites], &seen.writes) ||
      !absl::SimpleAtoi(fields[kStatDiscards], &seen.discards) ||
      !absl::SimpleAtoi(fields[kStatFlushes], &seen.flushes)) {
    return absl::InternalError(absl::StrCat("unreadable stat: ", text));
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
absl::Status Scenario::Quiesce() {
  if (backing_mounted_) {
    ASSIGN_OR_RETURN(
        FileDescriptor dir,
        BackingOpenat(DirFd::Cwd(), kBackingDir, O_RDONLY | O_DIRECTORY));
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
      ReadFileToString(absl::StrCat("/sys/block/", disk_, "/inflight")));
  ASSIGN_OR_RETURN(Seen second, Read());
  std::vector<std::string_view> counts =
      absl::StrSplit(inflight, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  if (counts.size() != 2 || counts[0] != "0" || counts[1] != "0" ||
      first != second) {
    return absl::InternalError(
        absl::StrCat("the backing disk is not quiet: inflight '", inflight,
                     "', before ", first.Words(), ", after ", second.Words()));
  }
  return absl::OkStatus();
}

// A window's start quiescence. If the last window left the backing clean it
// must cost what a quiescence of a clean filesystem costs: more means work the
// last window's end did not finish, which no window would count.
absl::Status Scenario::StartQuiesce() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(Quiesce());
  ASSIGN_OR_RETURN(Seen after, Read());
  Seen cost = Minus(after, before);
  if (expect_clean_ && cost != sync_control_) {
    return absl::InternalError(absl::StrCat(
        "the quiescence before a window cost ", cost.Words(),
        " where a clean filesystem's costs ", sync_control_.Words(),
        ": deferred work was left over and counted in no window"));
  }
  return absl::OkStatus();
}

// A window's closing quiescence is done again: the second must cost exactly
// what a clean filesystem's does, which proves the first left nothing and that
// the control subtracts additively.
absl::Status Scenario::CheckClean() {
  ASSIGN_OR_RETURN(Seen before, Read());
  RETURN_IF_ERROR(Quiesce());
  ASSIGN_OR_RETURN(Seen after, Read());
  Seen cost = Minus(after, before);
  if (cost != sync_control_) {
    return absl::InternalError(absl::StrCat(
        "the backing was not clean after a window's closing quiescence: "
        "another cost ",
        cost.Words(), " where a clean filesystem's costs ",
        sync_control_.Words()));
  }
  expect_clean_ = true;
  return absl::OkStatus();
}

// What a quiescence of a clean backing costs, and what its unmount costs,
// each measured twice, which must agree.
absl::Status Scenario::MeasureControls() {
  RETURN_IF_ERROR(Quiesce());
  std::array<Seen, 2> costs;
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(Quiesce());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
  }
  if (costs[0] != costs[1]) {
    return absl::InternalError(
        absl::StrCat("two quiescences of a clean backing cost ",
                     costs[0].Words(), " and ", costs[1].Words()));
  }
  sync_control_ = costs[0];
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(FlushBuffers());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
  }
  if (costs[0] != costs[1]) {
    return absl::InternalError(
        absl::StrCat("two flushes of a clean backing's buffers cost ",
                     costs[0].Words(), " and ", costs[1].Words()));
  }
  flush_control_ = costs[0];
  for (Seen &cost : costs) {
    ASSIGN_OR_RETURN(Seen before, Read());
    RETURN_IF_ERROR(UnmountBacking());
    ASSIGN_OR_RETURN(Seen after, Read());
    cost = Minus(after, before);
    RETURN_IF_ERROR(RemountBacking());
  }
  if (costs[0] != costs[1]) {
    return absl::InternalError(
        absl::StrCat("two unmounts of a clean backing cost ", costs[0].Words(),
                     " and ", costs[1].Words()));
  }
  unmount_control_ = costs[0];
  std::printf("SPINUP-CONTROL quiescence %s | flush %s | unmount %s\n",
              sync_control_.Words().c_str(), flush_control_.Words().c_str(),
              unmount_control_.Words().c_str());
  return absl::OkStatus();
}

// That this platform's counter sees reads at all: with every cache dropped, a
// read of a file's data and a stat of an inode nobody has touched must each
// show reads. A "0 reads" row means something only if they do.
absl::Status Scenario::CheckColdReads() {
  constexpr std::string_view kData = "/src/d0/f0";
  constexpr std::string_view kInode = "/src/d1/f5";
  RETURN_IF_ERROR(Quiesce());
  RETURN_IF_ERROR(FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_data, Read());
  RETURN_IF_ERROR(ReadFileToString(kData).status());
  ASSIGN_OR_RETURN(Seen after_data, Read());
  RETURN_IF_ERROR(FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_inode, Read());
  RETURN_IF_ERROR(
      BackingFstatat(DirFd::Cwd(), kInode, AT_SYMLINK_NOFOLLOW).status());
  ASSIGN_OR_RETURN(Seen after_inode, Read());
  uint64_t data_reads = Minus(after_data, before_data).reads;
  uint64_t inode_reads = Minus(after_inode, before_inode).reads;
  // And every inode of a directory of ten files and a subdirectory.
  RETURN_IF_ERROR(FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_walk, Read());
  RETURN_IF_ERROR(Walk("/src/d2"));
  ASSIGN_OR_RETURN(Seen after_walk, Read());
  std::printf(
      "SPINUP-COLDREAD file data reads %llu, inode stat reads %llu, walk of "
      "a directory reads %llu\n",
      static_cast<unsigned long long>(data_reads),
      static_cast<unsigned long long>(inode_reads),
      static_cast<unsigned long long>(Minus(after_walk, before_walk).reads));
  if (data_reads == 0 || inode_reads == 0) {
    return absl::InternalError(absl::StrCat(
        "this platform's counters did not see a cold read (data ", data_reads,
        ", inode ", inode_reads, "): a window's 0 reads would mean nothing"));
  }
  return absl::OkStatus();
}

absl::Status Scenario::Window(std::string_view name, Kind kind, Action action,
                              bool daemon_requests, End end, bool quiet_start) {
  // A window that follows one which ended with no sync starts where it left
  // off: what the earlier window left owed to the disk is this window's.
  if (quiet_start) RETURN_IF_ERROR(StartQuiesce());
  // With no daemon to receive FORGETs the kernel's inodes and dentries go
  // too: a start after a stop or a crash finds every cache cold, as after a
  // reboot.
  bool cold = mount_ == nullptr || !mount_->Running().ok();
  if (quiet_start) RETURN_IF_ERROR(FlushBuffersAtStart());
  RETURN_IF_ERROR(DropCaches(cold));
  ASSIGN_OR_RETURN(Seen before, Read());
  const DcfsMount *was = mount_.get();
  size_t log_before = was == nullptr ? 0 : was->Log().value_or("").size();
  std::string costs;
  if (daemon_requests && mount_ != nullptr) {
    // After the user's own I/O the disk is awake for a minute at least, and the
    // sync timer comes within it (guest/sync_timer_test.cc). Here, with the
    // kernel's writeback off, there is none: its point is asked for.
    bool timer_comes = kind == Kind::kAwake && end == End::kSync;
    auto with_timer = [&action, &mount = daemon_.mount,
                       timer_comes]() -> absl::Status {
      RETURN_IF_ERROR(action());
      if (!timer_comes) return absl::OkStatus();
      return RunCommand(
          {std::string(kTestutil), "sync-point", mount, "--", "/bin/true"});
    };
    ASSIGN_OR_RETURN(Costs made, CostsOf(daemon_, with_timer));
    costs = CostWords(made);
  } else {
    RETURN_IF_ERROR(action());
  }
  // A start made a new daemon, whose log is its own.
  absl::StrAppend(&costs, std::exchange(start_note_, ""),
                  LogLines(mount_.get(), mount_.get() == was ? log_before : 0));
  // The end: what the backing owes the disk is written now and counted here.
  if (end == End::kSync) RETURN_IF_ERROR(Quiesce());
  ASSIGN_OR_RETURN(Seen after, Read());
  if (end == End::kSync) RETURN_IF_ERROR(CheckClean());
  return Record(name, kind, end, Minus(after, before), std::move(costs));
}

// Puts a window's counts with the others, over the control of its end: the
// quiescence of a clean filesystem costs a request or two (ext4 sends a flush),
// and an unmount of one writes its superblocks.
absl::Status Scenario::Record(std::string_view name, Kind kind, End end,
                              const Seen &seen, std::string costs) {
  results_.push_back(CountWindow(Name(name), kind, end, seen, std::move(costs),
                                 sync_control_, unmount_control_));
  return absl::OkStatus();
}

absl::Status Scenario::Barrier() {
  return RunCommand({std::string(kTestutil), "barrier", daemon_.counters,
                     daemon_.mount, "--", absl::StrCat(daemon_.pid)});
}

// (A start that recovers rows on an ext4 mounted anew writes, by the kernel: at
// the mount's first open of a file its path, into the superblock (fs/ext4/
// file.c:ext4_sample_last_mounted, Linux v6.18), which else a user's first open
// would do, later; and, but for noatime, the access time of a directory it
// lists to name one opened by handle (fs/exportfs/expfs.c:get_name).)
absl::Status Scenario::StartDaemon() {
  ASSIGN_OR_RETURN(mount_, DcfsMount::Start({.source = std::string(kBackingDir),
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = cache_db_,
                                             .flags = {"stderrthreshold=0"}}));
  ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
  daemon_ = {.counters = std::string(kCounters),
             .mount = std::string(kMnt),
             .pid = pid};
  RETURN_IF_ERROR(Barrier());
  // The backing calls the start itself made (a recovery's probe of its dirty
  // rows), as the daemon counts them: whether the device saw them as reads is
  // the window's verdict.
  ASSIGN_OR_RETURN(std::string counters, ReadFileToString(kCounters));
  for (std::string_view line : absl::StrSplit(counters, '\n')) {
    if (line.starts_with(kBackingCalls)) {
      start_note_ = absl::StrCat(" start:", line);
    }
  }
  return absl::OkStatus();
}

// The kernel lets go of every dcfs inode (FORGET), and of its own inodes,
// dentries and page cache; done when the daemon holds none.
absl::Status Scenario::Forget() {
  RETURN_IF_ERROR(WriteStringToFile(kDropCaches, "3"));
  return RunCommand({std::string(kTestutil), "waitcount", daemon_.counters,
                     "lookup_nodes==0", "--", absl::StrCat(daemon_.pid)});
}

// SIGTERM: the daemon ends its run and leaves the mount dead.
absl::Status Scenario::StopByTerm() {
  ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
  RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
  ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return absl::InternalError(
        absl::StrCat("the daemon's exit: ", DescribeWaitStatus(wait_status)));
  }
  return absl::OkStatus();
}

// Maps a file written before for writing, and closes it.
absl::Status Scenario::MapAFile() {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(absl::StrCat(kMnt, "/d1/v0"), O_RDWR));
  ASSIGN_OR_RETURN(mapping_,
                   syscalls::mmap(nullptr, kFileBytes, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, file, 0));
  return file.Close();
}

// Writes to a file written before and closes it, its RELEASE left to come with
// the end of `in_flight_`: a descriptor in a socket's queue is a reference to
// the open file, whose end sends no FLUSH, which would wait for the daemon.
absl::Status Scenario::WriteHoldingTheRelease() {
  ASSIGN_OR_RETURN(in_flight_, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(absl::StrCat(kMnt, "/d1/v1"), O_WRONLY));
  RETURN_IF_ERROR(BackingWrite(file, "later", 5).status());
  std::array<std::byte, 1> byte = {};
  std::array<const FileDescriptor *, 1> passed = {&file};
  RETURN_IF_ERROR(Sendmsg(in_flight_.first, byte, passed).status());
  return file.Close();
}

// A plain umount(2) with the daemon held up from before the RELEASE to
// after it; the daemon then ends by itself.
absl::Status Scenario::UmountDroppingTheRelease() {
  RETURN_IF_ERROR(mount_->Stop());
  RETURN_IF_ERROR(in_flight_.first.Close());
  RETURN_IF_ERROR(in_flight_.second.Close());
  absl::Status unmounted = BackingUmount2(kMnt, 0);
  RETURN_IF_ERROR(mount_->Continue());
  RETURN_IF_ERROR(unmounted);
  return mount_->Reap().status();
}

absl::Status Scenario::Run() {
  ASSIGN_OR_RETURN(std::string device, syscalls::realpath(device_));
  disk_ = device.substr(device.rfind('/') + 1);
  RETURN_IF_ERROR(MountBacking());
  RETURN_IF_ERROR(Populate());
  RETURN_IF_ERROR(Mkdir("/tmp/ratchet-cache"));
  RETURN_IF_ERROR(CountInto(std::string(kCounters)));
  // The quiet kernel's writeback, pinned for the run (guest/init sets it too;
  // the pin says so in the test).
  ASSIGN_OR_RETURN(QuietWriteback quiet, QuietWriteback::Pin());
  // xfs's timers, at their largest: the quiescence that follows arms them.
  std::vector<SysctlPin> pins;
  if (fs_ == "xfs") {
    ASSIGN_OR_RETURN(SysctlPin log_worker,
                     SysctlPin::Set(kXfsLogWorker, kXfsLogWorkerMax));
    pins.push_back(std::move(log_worker));
    ASSIGN_OR_RETURN(SysctlPin block_gc,
                     SysctlPin::Set(kXfsBlockGc, kXfsBlockGcMax));
    pins.push_back(std::move(block_gc));
  }
  RETURN_IF_ERROR(SayClocks("start"));
  RETURN_IF_ERROR(MeasureControls());
  RETURN_IF_ERROR(CheckColdReads());
  // The cold reads dirtied atimes: written, so that the first window starts
  // clean.
  RETURN_IF_ERROR(Quiesce());
  RETURN_IF_ERROR(Quiesce());
  expect_clean_ = true;

  constexpr Kind kAsleep = Kind::kAsleep;
  constexpr Kind kAwake = Kind::kAwake;
  auto window = [this](std::string_view what, Kind kind, Action action,
                       bool requests = false, End end = End::kSync) {
    return Window(what, kind, action, requests, end);
  };
  auto forget = [&](std::string_view what) {
    return window(what, kAsleep, [this] { return Forget(); }, true);
  };
  auto walk = [&](std::string_view what) {
    return window(what, kAsleep, [] { return Walk(kMnt); }, true);
  };
  auto start = [&](std::string_view what) {
    return window(what, kAsleep, [this] { return StartDaemon(); });
  };
  auto burst = [&](std::string_view what, std::string_view prefix, int files) {
    return window(what, kAwake, [&] { return Burst(prefix, files); }, true);
  };
  auto idle_a_day = [&](std::string_view what) {
    return window(what, kAsleep, [] { return StepClock(); });
  };
  // The stop (SIGTERM), the umount of the dcfs mount, and the unmount of the
  // backing as a system shutdown does it; then the backing is mounted again.
  auto shutdown = [&](std::string_view suffix) -> absl::Status {
    RETURN_IF_ERROR(window(absl::StrCat("stop-term", suffix), kAsleep,
                           [this] { return StopByTerm(); }));
    RETURN_IF_ERROR(window(absl::StrCat("umount-dcfs", suffix), kAsleep,
                           [] { return UnmountDcfs(); }));
    RETURN_IF_ERROR(window(
        absl::StrCat("umount-backing", suffix), kAsleep,
        [this] { return UnmountBacking(); }, false, End::kNone));
    return RemountBacking();
  };

  // A fresh cache over a populated tree; the first walk is the one spin-up
  // per directory that is the product's design (an awake window).
  RETURN_IF_ERROR(start("mount-fresh"));
  RETURN_IF_ERROR(
      window("first-walk", kAwake, [] { return Walk(kMnt); }, true));
  RETURN_IF_ERROR(forget("forget"));
  RETURN_IF_ERROR(walk("walk"));
  // The user's writes, and the metadata walks that follow them.
  RETURN_IF_ERROR(burst("burst", "b", kBurstFiles));
  RETURN_IF_ERROR(walk("walk-after-burst"));
  RETURN_IF_ERROR(forget("forget-after-burst"));
  RETURN_IF_ERROR(walk("walk-after-forget"));
  // A day with no action, then the first request.
  RETURN_IF_ERROR(idle_a_day("idle-a-day"));
  RETURN_IF_ERROR(forget("forget-after-day"));
  RETURN_IF_ERROR(walk("walk-after-day"));
  // One file's data is read: the disk is up for the user.
  RETURN_IF_ERROR(window(
      "read-one", kAwake,
      [] { return ReadFileToString(absl::StrCat(kMnt, "/d1/f3")).status(); },
      true));
  RETURN_IF_ERROR(idle_a_day("idle-a-day-2"));
  RETURN_IF_ERROR(forget("forget-after-day-2"));
  RETURN_IF_ERROR(walk("walk-after-day-2"));
  // The stop after an idle time with nothing of the user's dirty.
  RETURN_IF_ERROR(shutdown("-idle"));
  RETURN_IF_ERROR(start("start"));
  RETURN_IF_ERROR(walk("walk-after-start"));
  RETURN_IF_ERROR(walk("walk-after-start-2"));
  // The stop right after a burst the backing has already written back.
  RETURN_IF_ERROR(burst("burst-2", "c", kSmallBurstFiles));
  RETURN_IF_ERROR(shutdown("-after-burst"));
  RETURN_IF_ERROR(start("start-after-burst"));
  RETURN_IF_ERROR(walk("walk-after-burst-start"));
  // A crash with dirty rows, and its recovery.
  RETURN_IF_ERROR(burst("burst-3", "e", kSmallBurstFiles));
  RETURN_IF_ERROR(window("crash", kAsleep, [this] { return mount_->Crash(); }));
  RETURN_IF_ERROR(start("start-recovery"));
  RETURN_IF_ERROR(walk("walk-after-recovery"));
  // The plain umount ends the daemon: the stop of a mount that only listed.
  RETURN_IF_ERROR(
      window("stop-umount", kAsleep, [this] { return mount_->Unmount(); }));
  // An emergency shutdown. A user browses a tree dcfs has not seen (a new
  // cache, so that its populations read the backing directories: the awake
  // window, which does not end with a sync, so that what dcfs's own reads left
  // pending on the backing stays pending: with the journal's commit interval
  // an hour, and nothing else that writes it, it stays pending whatever the
  // speed of the host); then the power goes: the daemon dies with no stop of
  // its own and the system unmounts the backing. What the second window writes
  // is what the first left owed (a directory's atime, a journal commit), with
  // the user doing nothing in it.
  cache_db_ = "/tmp/ratchet-cache/dcfs-2.db";
  RETURN_IF_ERROR(start("start-new-cache"));
  RETURN_IF_ERROR(window(
      "browse-new-tree", kAwake, [] { return Walk(kMnt); }, true, End::kNone));
  RETURN_IF_ERROR(Window(
      "power-cut-umount-backing", kAsleep,
      [this]() -> absl::Status {
        RETURN_IF_ERROR(mount_->Crash());
        return UnmountBacking();
      },
      false, End::kNone, /*quiet_start=*/false));
  RETURN_IF_ERROR(RemountBacking());
  RETURN_IF_ERROR(start("start-after-power-cut"));
  // A restart that keeps the backing mounted (an upgrade, a restart of the
  // mount unit), right after a burst: the stop and the start make no
  // request to the backing device, and the start carries the burst's dirty
  // rows as they are, so the walk after it reads nothing (russ,
  // 2026-12-22: "avoiding spinups during shutdown"; dcfs/backing.cc's
  // FinishRun and StartRun).
  RETURN_IF_ERROR(burst("burst-4", "s", kSmallBurstFiles));
  RETURN_IF_ERROR(
      window("stop-term-same-mount", kAsleep, [this] { return StopByTerm(); }));
  RETURN_IF_ERROR(
      window("umount-dcfs-same-mount", kAsleep, [] { return UnmountDcfs(); }));
  RETURN_IF_ERROR(start("start-same-mount"));
  RETURN_IF_ERROR(walk("walk-after-same-mount-start"));
  // A crash of that run, which wrote nothing: the start after it carries once
  // more the rows the run carried from the burst before the clean stop, so
  // neither it nor the walk after it reads anything (formal/dcfs_steps.tla,
  // CarriedAcross).
  RETURN_IF_ERROR(
      window("crash-carried", kAsleep, [this] { return mount_->Crash(); }));
  RETURN_IF_ERROR(start("start-recovery-carried"));
  RETURN_IF_ERROR(walk("walk-after-recovery-carried"));
  // The common stop right after a burst: a plain umount. Once the mount is
  // gone no mapping of a written file is left, so the stop records the
  // files from memory and the start trusts them (row F3038): none of the
  // three windows reads.
  RETURN_IF_ERROR(burst("burst-5", "u", kSmallBurstFiles));
  RETURN_IF_ERROR(window("stop-umount-after-burst", kAsleep,
                         [this] { return mount_->Unmount(); }));
  RETURN_IF_ERROR(start("start-after-umount"));
  RETURN_IF_ERROR(walk("walk-after-umount-start"));
  // Files written and closed, then covered by dcfs's own sync point, and
  // nothing since, but the kernel still caches them; then a system shutdown.
  // The stop finds each as its last close left it and marks none, so the
  // start over the backing mounted anew reads none, nor does the walk
  // (DirCacheFS::ReconcileWritten). But on ext4, where their rows wait for a
  // later change, a start after a new mount reads them again; what it writes is
  // the kernel's own (StartDaemon).
  auto sync_point = [&](std::string_view what, Kind kind) {
    return window(
        what, kind,
        []() -> absl::Status {
          RETURN_IF_ERROR(StepClock());
          return BackingFstatat(DirFd::Cwd(), kMnt, 0).status();
        },
        true);
  };
  RETURN_IF_ERROR(window(
      "write-files", kAwake,
      []() -> absl::Status {
        std::string content(kFileBytes, 'v');
        // As rsync and most editors write one: a temporary file, renamed
        // after its close, which moves its ctime.
        for (int file = 0; file < kSmallBurstFiles; ++file) {
          std::string name = absl::StrCat(kMnt, "/d1/v", file);
          std::string temporary = absl::StrCat(name, ".tmp");
          RETURN_IF_ERROR(WriteFile(temporary, content));
          RETURN_IF_ERROR(
              BackingRenameat2(DirFd::Cwd(), temporary, DirFd::Cwd(), name, 0));
        }
        return absl::OkStatus();
      },
      true));
  RETURN_IF_ERROR(sync_point("sync-point", kAwake));
  RETURN_IF_ERROR(shutdown("-synced"));
  RETURN_IF_ERROR(start("start-after-synced"));
  RETURN_IF_ERROR(walk("walk-after-synced-start"));
  // A mapping of a file outlives a restart. The start keeps the file, whose
  // row no sync point clears while the mapping lives: none runs for it, a
  // day on, with a request to wake dcfs (row F3020). (The start looks the
  // kept file's name up again, as for a file open on the dead mount: awake.)
  RETURN_IF_ERROR(
      window("map-a-file", kAwake, [this] { return MapAFile(); }, true));
  RETURN_IF_ERROR(
      window("stop-term-mapped", kAsleep, [this] { return StopByTerm(); }));
  RETURN_IF_ERROR(window("umount-dcfs-mapped", kAsleep,
                         [] { return BackingUmount2(kMnt, MNT_DETACH); }));
  RETURN_IF_ERROR(
      window("start-mapped", kAwake, [this] { return StartDaemon(); }));
  RETURN_IF_ERROR(sync_point("idle-a-day-mapped", kAsleep));
  RETURN_IF_ERROR(sync_point("idle-a-day-mapped-2", kAsleep));
  RETURN_IF_ERROR(window(
      "unmap", kAwake,
      [this] { return syscalls::munmap(mapping_, kFileBytes); }, true));
  RETURN_IF_ERROR(
      window("stop-umount-2", kAsleep, [this] { return mount_->Unmount(); }));
  // A program writes and closes, and an ordinary umount follows at once,
  // before the daemon has read the close's RELEASE: the kernel drops it. The
  // stop is clean all the same (dcfs/superblock_probe.h), so neither it nor
  // the start nor the walk reads.
  // (A walk first, awake: it reads the xattrs of the file kept above, which
  // no walk has asked for since.)
  RETURN_IF_ERROR(start("start-3"));
  RETURN_IF_ERROR(
      window("walk-awake", kAwake, [] { return Walk(kMnt); }, true));
  RETURN_IF_ERROR(window(
      "write-one", kAwake, [this] { return WriteHoldingTheRelease(); }, true));
  RETURN_IF_ERROR(window("stop-umount-release-lost", kAsleep,
                         [this] { return UmountDroppingTheRelease(); }));
  RETURN_IF_ERROR(start("start-after-release-lost"));
  RETURN_IF_ERROR(walk("walk-after-release-lost"));
  RETURN_IF_ERROR(
      window("stop-umount-3", kAsleep, [this] { return mount_->Unmount(); }));
  RETURN_IF_ERROR(window(
      "umount-backing-final", kAsleep, [this] { return UnmountBacking(); },
      false, End::kNone));
  return SayClocks("end");
}

TEST(SpinupRatchetTest, EveryAsleepWindowIsAsTheTableSays) {
  Scenario scenario(Option("fs", "ext4"), Option("atime", "relatime"),
                    Option("backing", "/dev/vdc"));
  ASSERT_THAT(scenario.Run(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(kTable));
  ASSERT_OK_AND_ASSIGN(Table table, ParseTable(text));
  std::vector<std::string> problems =
      Judge(scenario.Platform(), scenario.Fs(), scenario.Atime(),
            scenario.Results(), table);
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
