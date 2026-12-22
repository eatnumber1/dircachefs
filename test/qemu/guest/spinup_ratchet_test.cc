// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The spin-up ratchet (russ, 2026-12-22: "we should be optimizing on
// minimizing spinups"): one fixed scenario of user actions over a dcfs mount
// whose backing filesystem is a disk of its own, cut into named WINDOWS. A
// window is ASLEEP-ELIGIBLE when the user's action in it is metadata-only or
// nothing, so that the disk could stay asleep if dcfs were perfect, and AWAKE
// when the user's own data I/O needs the disk. What is counted is whether the
// backing device saw any request in an asleep-eligible window: reads, writes,
// flushes or discards, from /sys/block/<disk>/stat. The table
// test/qemu/spinup_ratchet.txt says, for each platform, filesystem and backing
// atime option, which windows spin up and by how many requests; the test
// requires it EXACTLY, so a regression fails and an improvement must lower
// the table in the same change.
//
// Why a window's verdict does not depend on the clock or on load:
//   * its start is a quiescence: syncfs of the backing, then freeze and thaw
//     (which finish what a filesystem defers: xfs's inode inactivation and log
//     covering, a journal commit, btrfs's transaction), then a syncfs again
//     (the thaw leaves ext4's superblock dirty), then the kernel's page cache
//     and buffers are dropped (drop_caches 1) so that a backing call that needs
//     data the daemon's own cache lacks must read the device. The kernel's
//     inodes and dentries stay, as in a real run, and so do the dcfs inodes
//     (no FORGET): "the kernel forgets" is a window of its own (drop_caches 3,
//     then the daemon's lookup_nodes settles: an event of its counters file,
//     not a wait for a time). With no daemon running the caches go whole.
//   * its end is a syncfs of the backing with no freeze (the freeze of an xfs
//     writes a log record of its own): what dcfs left dirty on the backing is
//     a spin-up that comes when the kernel's writeback timer fires, so it is
//     counted in the window that made it. The kernel's own timers decide
//     nothing: the quiet kernel (guest/init, pinned below) has periodic
//     writeback off and an expiry of a day, so nothing is written between the
//     two readings but what the action caused, and the end reading is taken
//     after the syncfs returned with no request in flight (an error if there
//     is one: Quiesce).
//   * a syncfs of a quiet ext4 is a write and a flush of its own, and the
//     unmount of a quiet filesystem writes its superblocks: the control
//     windows measure that on this very filesystem and every other window is
//     counted over it.
//   * "idle a day" is an event: the real-time clock, the one dcfs and the
//     kernel read, is set forward, never waited for.
//   * the ext4 mount turns off its background threads (inode table zeroing,
//     bitmap prefetch), which read and write at a time of their own.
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

using Action = absl::FunctionRef<absl::Status()>;

constexpr std::string_view kBackingDir = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kTable = "/test/data/spinup_ratchet.txt";
constexpr std::string_view kDropCaches = "/proc/sys/vm/drop_caches";
constexpr std::string_view kCounters = "/tmp/ratchet.counters";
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
// A row of the table is `KEY COUNT | reads R writes W flushes F discards D`:
// the words after the bar, and the places of the four numbers among them.
constexpr size_t kRowWords = 8;
constexpr size_t kRowReads = 1;
constexpr size_t kRowWrites = 3;
constexpr size_t kRowFlushes = 5;
constexpr size_t kRowDiscards = 7;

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

// Whether `a` and `b` have the same kinds of request, not the same counts.
bool SameKinds(const Seen &a, const Seen &b) {
  return (a.reads != 0) == (b.reads != 0) &&
         (a.writes != 0) == (b.writes != 0) &&
         (a.flushes != 0) == (b.flushes != 0) &&
         (a.discards != 0) == (b.discards != 0);
}

// kBaseline: a control window, whose requests are what the end of a window
// (or an unmount) costs on a quiet filesystem.
enum class Kind { kAsleep, kAwake, kBaseline };
// How a window ends: a syncfs of the backing, or nothing (the unmount of the
// backing is the action, and ends it).
enum class End { kSync, kNone };

std::string_view KindName(Kind kind) {
  if (kind == Kind::kAsleep) return "asleep";
  if (kind == Kind::kAwake) return "awake";
  return "control";
}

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
// a symlink. No file's data is read.
absl::Status Walk(std::string_view root) {
  std::vector<std::string> pending = {std::string(root)};
  while (!pending.empty()) {
    std::string dir = std::move(pending.back());
    pending.pop_back();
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

// What the daemon's log says since `mark`, without what every start says: the
// cause of what the daemon did.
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
  absl::StatusOr<Seen> Read();
  absl::Status Quiesce(bool freeze);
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
  std::string cache_db_ = "/tmp/ratchet-cache/dcfs.db";
  Seen sync_control_;
  Seen unmount_control_;
};

absl::Status Scenario::MountBacking() {
  uint64_t flags = 0;
  if (atime_ == "noatime") flags |= MS_NOATIME;
  if (atime_ == "lazytime") flags |= MS_LAZYTIME;
  // ext4's background work that reads and writes the disk at a time of its
  // own: the thread that zeroes the inode tables and the prefetch of the
  // block bitmaps (sync_point_cost_test.cc mounts the same way).
  std::string data =
      fs_ == "ext4" ? "noinit_itable,no_prefetch_block_bitmaps" : "";
  RETURN_IF_ERROR(BackingMount(device_.c_str(), kBackingDir, fs_.c_str(), flags,
                               data.empty() ? nullptr : data.c_str()));
  backing_mounted_ = true;
  return absl::OkStatus();
}

// What a system shutdown does to the backing: unmount it.
absl::Status Scenario::UnmountBacking() {
  RETURN_IF_ERROR(BackingUmount2(kBackingDir, 0));
  backing_mounted_ = false;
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
// filesystem defers (xfs's inode inactivation and log covering). No request
// may be in flight afterwards and the counters must not move between two
// readings around that check: an error otherwise, never a wait.
absl::Status Scenario::Quiesce(bool freeze) {
  if (backing_mounted_) {
    ASSIGN_OR_RETURN(
        FileDescriptor dir,
        BackingOpenat(DirFd::Cwd(), kBackingDir, O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingSyncfs(dir));
    if (freeze && BackingIoctl<FIFREEZE>(dir, 0).ok()) {
      RETURN_IF_ERROR(BackingIoctl<FITHAW>(dir, 0).status());
      // The thaw leaves what it changed (ext4's superblock) dirty: written
      // here, before the reading, not by the window's own end.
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

absl::Status Scenario::Window(std::string_view name, Kind kind, Action action,
                              bool daemon_requests, End end, bool quiet_start) {
  // A window that follows one which ended with no sync starts where it left
  // off: what the earlier window left owed to the disk is this window's.
  if (quiet_start) RETURN_IF_ERROR(Quiesce(/*freeze=*/true));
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
  absl::StrAppend(&costs,
                  LogLines(mount_.get(), mount_.get() == was ? log_before : 0));
  // The end of an asleep window is a syncfs alone (what the backing owes the
  // disk is written now and counted here); an awake one may freeze.
  if (end == End::kSync) {
    RETURN_IF_ERROR(Quiesce(/*freeze=*/kind == Kind::kAwake));
  }
  ASSIGN_OR_RETURN(Seen after, Read());
  return Record(name, kind, end, Minus(after, before), std::move(costs));
}

// Puts a window's counts with the others, over the control of its kind: a
// syncfs of a clean filesystem is itself a request or two (ext4 sends a
// flush), and an unmount of a quiet one writes its superblocks. The control
// windows measure that, twice, and every other window is judged by what it
// has over it.
absl::Status Scenario::Record(std::string_view name, Kind kind, End end,
                              const Seen &seen, std::string costs) {
  Observed observed = {.name = Name(name),
                       .kind = kind,
                       .end = end,
                       .seen = seen,
                       .excess = seen,
                       .costs = std::move(costs)};
  Seen &control = end == End::kSync ? sync_control_ : unmount_control_;
  if (kind == Kind::kBaseline) {
    if (control.Total() != 0 && control != seen) {
      return absl::InternalError(absl::StrCat(
          "the control window ", observed.name, " saw ", seen.Words(),
          " where the last control saw ", control.Words()));
    }
    control = seen;
  }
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
  return Barrier();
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
    return MountBacking();
  };

  // The controls: what the end of a window costs on this filesystem with
  // nothing done (twice, which must agree), and what the unmount of the
  // backing costs with dcfs never started.
  RETURN_IF_ERROR(
      window("control-null", Kind::kBaseline, [] { return absl::OkStatus(); }));
  RETURN_IF_ERROR(window("control-null-2", Kind::kBaseline,
                         [] { return absl::OkStatus(); }));
  RETURN_IF_ERROR(window(
      "control-umount-backing", Kind::kBaseline,
      [this] { return UnmountBacking(); }, false, End::kNone));
  RETURN_IF_ERROR(MountBacking());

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
  // pending on the backing stays pending); then the power goes: the daemon
  // dies with no stop of its own and the system unmounts the backing. What the
  // second window writes is what the first left owed (a directory's atime, a
  // journal commit), with the user doing nothing in it.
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
  RETURN_IF_ERROR(MountBacking());
  RETURN_IF_ERROR(start("start-after-power-cut"));
  RETURN_IF_ERROR(
      window("stop-umount-2", kAsleep, [this] { return mount_->Unmount(); }));
  return window(
      "umount-backing-final", kAsleep, [this] { return UnmountBacking(); },
      false, End::kNone);
}

// One row of the table.
struct Row {
  Seen seen;
  uint64_t count = 0;
  bool used = false;
};

absl::StatusOr<absl::btree_map<std::string, Row>> LoadTable() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(kTable));
  absl::btree_map<std::string, Row> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> halves = absl::StrSplit(line, " | ");
    std::vector<std::string_view> head =
        absl::StrSplit(halves[0], ' ', absl::SkipEmpty());
    std::vector<std::string_view> tail =
        halves.size() == 2 ? absl::StrSplit(halves[1], ' ', absl::SkipEmpty())
                           : std::vector<std::string_view>();
    Row row;
    if (head.size() != 2 || !absl::SimpleAtoi(head[1], &row.count) ||
        tail.size() != kRowWords ||
        !absl::SimpleAtoi(tail[kRowReads], &row.seen.reads) ||
        !absl::SimpleAtoi(tail[kRowWrites], &row.seen.writes) ||
        !absl::SimpleAtoi(tail[kRowFlushes], &row.seen.flushes) ||
        !absl::SimpleAtoi(tail[kRowDiscards], &row.seen.discards) ||
        row.count != row.seen.Total()) {
      return absl::InvalidArgumentError(
          absl::StrCat("a row of ", kTable,
                       " is not `KEY COUNT | reads R writes W flushes "
                       "F discards D` with COUNT the sum: ",
                       line));
    }
    rows.emplace(std::string(head[0]), row);
  }
  return rows;
}

std::string RowText(std::string_view key, const Seen &seen) {
  return absl::StrCat(key, " ", seen.Total(), " | ", seen.Words());
}

// What is wrong with one asleep-eligible window against its row, if anything.
std::string Problem(std::string_view key, const Observed &window,
                    const Seen &want, bool exact) {
  if (exact ? want == window.excess : SameKinds(want, window.excess)) return "";
  bool worse = window.excess.Total() > want.Total() ||
               (!exact && window.excess.Total() != 0 && want.Total() == 0);
  std::string fix =
      worse ? "dcfs made a request on a disk that could be asleep: remove it "
              "(a row may not grow)"
            : absl::StrCat("dcfs does better than the table: lower the row ",
                           "to `", RowText(key, window.excess),
                           "` (or delete it if asleep) in "
                           "test/qemu/spinup_ratchet.txt");
  return absl::StrCat(
      "window ", key, ": the backing device saw ", window.excess.Words(),
      " over the control where the table says ",
      want.Total() == 0 ? "asleep" : want.Words(), "; fix: ", fix);
}

// Shows a window, and judges it against its row if it is asleep-eligible: what
// is wrong, or nothing. An awake window is shown, not judged; a control is what
// the end of a window costs, shown too.
std::string JudgeWindow(std::string_view prefix, bool exact,
                        const Observed &window,
                        absl::btree_map<std::string, Row> &table,
                        int *spinups) {
  std::string key = absl::StrCat(prefix, window.name);
  std::printf("SPINUP-WINDOW %s %s raw %s | excess %s%s | %s\n", key.c_str(),
              std::string(KindName(window.kind)).c_str(),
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
  if (window.excess.Total() != 0) {
    ++*spinups;
    std::printf("SPINUP-ROW %s\n", RowText(key, window.excess).c_str());
  }
  auto row = table.find(key);
  Seen want;
  if (row != table.end()) {
    want = row->second.seen;
    row->second.used = true;
  }
  return Problem(key, window, want, exact);
}

// What is wrong with the run against the table, one line each.
std::vector<std::string> Judge(const Scenario &scenario,
                               absl::btree_map<std::string, Row> &table) {
  std::vector<std::string> problems;
  int spinups = 0;
  // In a UML guest in virtual time the requests of every window are the same
  // in every run, and the table's counts are compared whole. In a guest that
  // runs in real time the block layer merges adjacent requests as their timing
  // falls (one btrfs window wrote 5 requests in four runs and 7 in the fifth),
  // so only which kinds of request a window had (reads, writes, flushes,
  // discards) is compared.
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
  ASSERT_OK_AND_ASSIGN(auto table, LoadTable());
  std::vector<std::string> problems = Judge(scenario, table);
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
