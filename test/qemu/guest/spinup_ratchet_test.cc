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
// test requires it EXACTLY (the counts of a UML guest in virtual time, the
// kinds present in a guest that runs in real time), so a regression fails and
// an improvement must lower the table in the same change.
//
// What makes a window's verdict independent of the clock and of load:
//   * Its start is a quiescence: syncfs of the backing, freeze and thaw (which
//     finish what a filesystem defers: xfs's inode inactivation and log
//     covering, a journal commit, btrfs's transaction), then a syncfs again
//     (the thaw leaves ext4's superblock dirty), then the kernel's page cache
//     and buffers are dropped (drop_caches 1) so that a backing call that needs
//     data the daemon's own cache lacks must read the device. The kernel's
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
//   * The UML guest sees cold reads (a check before the scenario requires it,
//     and prints how many) but issues fewer, larger read requests than a
//     virtio disk: the same 34 backing calls of an ext4 recovery were 4 reads
//     in a QEMU guest and 0 in the UML one, a cold directory walk 6 and 2. So
//     a `reads` row of uml-tt is a lower bound of what a real disk sees, and
//     the qemu rows are the ratchet for whether there are any reads.
// A window that sends requests to the daemon ends with testutil's barrier (a
// STATFS, which the daemon ends in request order), so that the daemon's
// after-reply work is inside the window.

#include <bits/time.h>
#include <fcntl.h>
#include <linux/fs.h>
// include-cleaner looks for SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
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

#include "absl/container/btree_map.h"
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
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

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

// The four kinds of request, in the order the table lists them.
enum class Req { kReads, kWrites, kFlushes, kDiscards };
constexpr std::array<Req, 4> kReqs = {Req::kReads, Req::kWrites, Req::kFlushes,
                                      Req::kDiscards};

std::string_view ReqName(Req req) {
  switch (req) {
    case Req::kReads:
      return "reads";
    case Req::kWrites:
      return "writes";
    case Req::kFlushes:
      return "flushes";
    case Req::kDiscards:
      return "discards";
  }
  return "";
}

struct Seen {
  uint64_t reads = 0;
  uint64_t writes = 0;
  uint64_t discards = 0;
  uint64_t flushes = 0;
  bool operator==(const Seen &) const = default;
  bool AtLeast(const Seen &other) const {
    return reads >= other.reads && writes >= other.writes &&
           discards >= other.discards && flushes >= other.flushes;
  }
  uint64_t Of(Req req) const {
    switch (req) {
      case Req::kReads:
        return reads;
      case Req::kWrites:
        return writes;
      case Req::kFlushes:
        return flushes;
      case Req::kDiscards:
        return discards;
    }
    return 0;
  }
  uint64_t Total() const { return reads + writes + discards + flushes; }
  std::string Words() const {
    return absl::StrCat("reads ", reads, " writes ", writes, " flushes ",
                        flushes, " discards ", discards);
  }
};

Seen Minus(const Seen &after, const Seen &before) {
  return {.reads = after.reads - before.reads,
          .writes = after.writes - before.writes,
          .discards = after.discards - before.discards,
          .flushes = after.flushes - before.flushes};
}

enum class Kind { kAsleep, kAwake };
// How a window ends: a quiescence of the backing, or nothing (the unmount of
// the backing is the action, and ends it).
enum class End { kSync, kNone };

struct Observed {
  std::string name;
  Kind kind = Kind::kAsleep;
  End end = End::kSync;
  Seen seen;              // what the device saw
  Seen excess;            // what it saw over the control's
  bool excess_ok = true;  // false: the window saw less than the control
  std::string costs;      // the daemon's counters and log lines of the window
};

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
  std::string Name(std::string_view what) {
    return absl::StrFormat("w%02d-%s", ++number_, what);
  }

  std::string fs_;
  std::string atime_;
  std::string device_;  // the backing disk's node (/dev/vdc)
  std::string disk_;    // its kernel name (vdc, ubdc)
  std::unique_ptr<DcfsMount> mount_;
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
    data = "commit=300";
  }
  RETURN_IF_ERROR(BackingMount(device_.c_str(), kBackingDir, fs_.c_str(), flags,
                               data.empty() ? nullptr : data.c_str()));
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
    if (BackingIoctl<FIFREEZE>(dir, 0).ok()) {
      RETURN_IF_ERROR(BackingIoctl<FITHAW>(dir, 0).status());
      RETURN_IF_ERROR(BackingSyncfs(dir));
    }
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
  std::printf("SPINUP-CONTROL quiescence %s | unmount %s\n",
              sync_control_.Words().c_str(), unmount_control_.Words().c_str());
  return absl::OkStatus();
}

// That this platform's counter sees reads at all: with every cache dropped, a
// read of a file's data and a stat of an inode nobody has touched must each
// show reads. A "0 reads" row means something only if they do.
absl::Status Scenario::CheckColdReads() {
  constexpr std::string_view kData = "/src/d0/f0";
  constexpr std::string_view kInode = "/src/d1/f5";
  RETURN_IF_ERROR(Quiesce());
  RETURN_IF_ERROR(WriteStringToFile(kDropCaches, "3"));
  ASSIGN_OR_RETURN(Seen before_data, Read());
  RETURN_IF_ERROR(ReadFileToString(kData).status());
  ASSIGN_OR_RETURN(Seen after_data, Read());
  RETURN_IF_ERROR(WriteStringToFile(kDropCaches, "3"));
  ASSIGN_OR_RETURN(Seen before_inode, Read());
  RETURN_IF_ERROR(
      BackingFstatat(DirFd::Cwd(), kInode, AT_SYMLINK_NOFOLLOW).status());
  ASSIGN_OR_RETURN(Seen after_inode, Read());
  uint64_t data_reads = Minus(after_data, before_data).reads;
  uint64_t inode_reads = Minus(after_inode, before_inode).reads;
  // And every inode of a directory of ten files and a subdirectory.
  RETURN_IF_ERROR(WriteStringToFile(kDropCaches, "3"));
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
  RETURN_IF_ERROR(WriteStringToFile(kDropCaches, cold ? "3" : "1"));
  ASSIGN_OR_RETURN(Seen before, Read());
  const DcfsMount *was = mount_.get();
  size_t log_before = was == nullptr ? 0 : was->Log().value_or("").size();
  std::string costs;
  if (daemon_requests && mount_ != nullptr) {
    ASSIGN_OR_RETURN(Costs made, CostsOf(daemon_, action));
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
  Observed observed = {.name = Name(name),
                       .kind = kind,
                       .end = end,
                       .seen = seen,
                       .excess = seen,
                       .costs = std::move(costs)};
  const Seen &control = end == End::kSync ? sync_control_ : unmount_control_;
  if (kind == Kind::kAsleep) {
    observed.excess_ok = seen.AtLeast(control);
    if (observed.excess_ok) observed.excess = Minus(seen, control);
  }
  results_.push_back(std::move(observed));
  return absl::OkStatus();
}

absl::Status Scenario::Barrier() {
  return RunCommand({std::string(kTestutil), "barrier", daemon_.counters,
                     daemon_.mount, "--", absl::StrCat(daemon_.pid)});
}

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
  RETURN_IF_ERROR(
      window("stop-umount-2", kAsleep, [this] { return mount_->Unmount(); }));
  RETURN_IF_ERROR(window(
      "umount-backing-final", kAsleep, [this] { return UnmountBacking(); },
      false, End::kNone));
  return SayClocks("end");
}

// The table: one row for each kind of request of each spinning window,
// `PLATFORM.FS.ATIME.WINDOW.KIND COUNT`, optionally `| reason`, in sorted
// order.
struct Row {
  uint64_t count = 0;
  bool used = false;
};
using Table = absl::btree_map<std::string, Row>;

absl::StatusOr<Table> ParseTable(std::string_view text) {
  Table rows;
  std::string last;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> words = absl::StrSplit(
        line.substr(0, line.find(" | ")), ' ', absl::SkipEmpty());
    Row parsed;
    if (words.size() != 2 || !absl::SimpleAtoi(words[1], &parsed.count) ||
        parsed.count == 0) {
      return absl::InvalidArgumentError(absl::StrCat(
          "a row of the table is not `KEY COUNT` with COUNT above 0: ", line));
    }
    bool known = false;
    for (Req req : kReqs) {
      known = known || words[0].ends_with(absl::StrCat(".", ReqName(req)));
    }
    if (!known) {
      return absl::InvalidArgumentError(absl::StrCat(
          "a row's key does not end in a kind of request: ", line));
    }
    if (!last.empty() && words[0] <= last) {
      return absl::InvalidArgumentError(absl::StrCat(
          "the rows are not in sorted order, with no duplicate, at: ", line));
    }
    last = std::string(words[0]);
    rows.emplace(last, parsed);
  }
  return rows;
}

std::string RowText(std::string_view key, Req req, uint64_t count) {
  return absl::StrCat(key, ".", ReqName(req), " ", count);
}

// What is wrong with one kind of request of an asleep-eligible window against
// its row, if anything. `exact`: the counts are compared whole; otherwise only
// whether there are any.
std::string Problem(std::string_view key, Req req, uint64_t got, uint64_t want,
                    bool exact) {
  if (exact ? want == got : (want != 0) == (got != 0)) return "";
  bool worse = exact ? got > want : got != 0;
  std::string fix =
      worse
          ? "dcfs made a request on a disk that could be asleep: remove it "
            "(a row may not grow)"
          : absl::StrCat("dcfs does better than the table: lower the row to `",
                         RowText(key, req, got),
                         "` (or delete it if 0) in "
                         "test/qemu/spinup_ratchet.txt");
  return absl::StrCat("window ", key, ": the backing device saw ", got, " ",
                      ReqName(req), " over the control where the table says ",
                      want, "; fix: ", fix);
}

// Shows a window, and judges it against its rows if it is asleep-eligible:
// what is wrong, one line each, or nothing. An awake window is shown, not
// judged.
std::string JudgeWindow(std::string_view prefix, bool exact,
                        const Observed &window, Table &table, int *spinups) {
  std::string key = absl::StrCat(prefix, window.name);
  std::printf("SPINUP-WINDOW %s %s raw %s | excess %s%s | %s\n", key.c_str(),
              window.kind == Kind::kAsleep ? "asleep" : "awake",
              window.seen.Words().c_str(), window.excess.Words().c_str(),
              window.excess_ok ? "" : " (BELOW THE CONTROL)",
              window.costs.c_str());
  if (window.kind != Kind::kAsleep) return "";
  if (!window.excess_ok) {
    return absl::StrCat(
        "window ", key, ": the backing device saw ", window.seen.Words(),
        ", less than the control's; fix: the control of this window is "
        "wrong, see Scenario::Record");
  }
  if (window.excess.Total() != 0) ++*spinups;
  std::vector<std::string> problems;
  for (Req req : kReqs) {
    uint64_t got = window.excess.Of(req);
    if (got != 0) {
      std::printf("SPINUP-ROW %s\n", RowText(key, req, got).c_str());
    }
    uint64_t want = 0;
    auto row = table.find(absl::StrCat(key, ".", ReqName(req)));
    if (row != table.end()) {
      want = row->second.count;
      row->second.used = true;
    }
    std::string problem = Problem(key, req, got, want, exact);
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
  return absl::StrJoin(problems, "\n");
}

// What is wrong with the run against the table, one line each.
std::vector<std::string> Judge(const Scenario &scenario, Table &table) {
  std::vector<std::string> problems;
  int spinups = 0;
  // In a UML guest in virtual time the requests of every window are the same
  // in every run, and the table's counts are compared whole. In a guest that
  // runs in real time the block layer merges adjacent requests as their timing
  // falls (one btrfs window wrote 5 requests in four runs and 7 in the fifth),
  // so only whether a window had any request of a kind is compared. A
  // sanitizer or coverage build runs only the QEMU targets.
  bool exact = scenario.Platform() == "uml-tt";
  std::string prefix = absl::StrCat(scenario.Platform(), ".", scenario.Fs(),
                                    ".", scenario.Atime(), ".");
  for (const Observed &window : scenario.Results()) {
    std::string problem = JudgeWindow(prefix, exact, window, table, &spinups);
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
  for (const auto &[key, row] : table) {
    if (key.starts_with(prefix) && !row.used) {
      problems.push_back(absl::StrCat("row ", key,
                                      " names no asleep window of the "
                                      "scenario; fix: delete it"));
    }
  }
  std::printf("SPINUP-COUNT %s%d\n", prefix.c_str(), spinups);
  return problems;
}

TEST(SpinupRatchetTest, EveryAsleepWindowIsAsTheTableSays) {
  Scenario scenario(Option("fs", "ext4"), Option("atime", "relatime"),
                    Option("backing", "/dev/vdc"));
  ASSERT_THAT(scenario.Run(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(kTable));
  ASSERT_OK_AND_ASSIGN(Table table, ParseTable(text));
  std::vector<std::string> problems = Judge(scenario, table);
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

// The judging, on made-up windows: no guest I/O.
Observed Made(Seen excess) {
  return {.name = "w01-made", .kind = Kind::kAsleep, .excess = excess};
}

TEST(SpinupRatchetJudgeTest, AWindowBelowItsControlIsAProblem) {
  Observed window = Made({});
  window.excess_ok = false;
  Table table;
  int spinups = 0;
  EXPECT_THAT(JudgeWindow("p.", true, window, table, &spinups),
              HasSubstr("less than the control"));
}

TEST(SpinupRatchetJudgeTest, MoreReadsAndFewerWritesIsARegression) {
  // The row has 2 writes; the window has 2 reads and no writes: the totals are
  // the same, and both kinds are wrong, the reads for the worse.
  Table table = *ParseTable("p.w01-made.writes 2\n");
  int spinups = 0;
  std::string problem =
      JudgeWindow("p.", true, Made({.reads = 2}), table, &spinups);
  EXPECT_THAT(problem, HasSubstr("saw 2 reads"));
  EXPECT_THAT(problem, HasSubstr("remove it"));
  EXPECT_THAT(problem, HasSubstr("lower the row to `p.w01-made.writes 0`"));
}

TEST(SpinupRatchetJudgeTest, KindsOnlyIgnoresTheCounts) {
  Table table = *ParseTable("p.w01-made.writes 2\n");
  int spinups = 0;
  EXPECT_EQ(JudgeWindow("p.", false, Made({.writes = 7}), table, &spinups), "");
  EXPECT_EQ(spinups, 1);
}

TEST(SpinupRatchetJudgeTest, AnExactRowIsHeldBothWays) {
  Table table = *ParseTable("p.w01-made.writes 2\n");
  int spinups = 0;
  EXPECT_THAT(JudgeWindow("p.", true, Made({.writes = 3}), table, &spinups),
              HasSubstr("remove it"));
  Table again = *ParseTable("p.w01-made.writes 2\n");
  EXPECT_THAT(JudgeWindow("p.", true, Made({.writes = 1}), again, &spinups),
              HasSubstr("lower the row"));
}

TEST(SpinupRatchetTableTest, ARowThatIsNotAKeyAndACountIsRefused) {
  EXPECT_THAT(ParseTable("p.w01-made.writes\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("p.w01-made.writes two\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("p.w01-made.writes 0\n").status(), Not(IsOk()));
  EXPECT_THAT(ParseTable("p.w01-made.writes 1 2\n").status(), Not(IsOk()));
}

TEST(SpinupRatchetTableTest, AKeyWithNoKindOfRequestIsRefused) {
  EXPECT_THAT(ParseTable("p.w01-made.syncs 1\n").status().ToString(),
              HasSubstr("kind of request"));
}

TEST(SpinupRatchetTableTest, RowsOutOfOrderOrTwiceAreRefused) {
  EXPECT_THAT(ParseTable("p.w02.reads 1\np.w01.reads 1\n").status().ToString(),
              HasSubstr("sorted"));
  EXPECT_THAT(ParseTable("p.w01.reads 1\np.w01.reads 1\n").status().ToString(),
              HasSubstr("sorted"));
}

TEST(SpinupRatchetTableTest, CommentsAndReasonsAreAllowed) {
  absl::StatusOr<Table> table =
      ParseTable("# a comment\n\np.w01.flushes 1 | the stop's syncfs\n");
  ASSERT_THAT(table.status(), IsOk());
  EXPECT_EQ(table->size(), 1u);
}

}  // namespace
}  // namespace dcfs
