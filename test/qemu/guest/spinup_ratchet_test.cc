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
//     (@bedrock//test/qemu:seeded_uuid.cc, uml_images.cc); what mkfs itself
//     chooses for xfs and btrfs (inode generations, timestamps) is not pinned,
//     and five runs per target still gave the same counts. A QEMU guest pins
//     none of that and compares kinds only.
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

#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep
// include-cleaner looks for SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>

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
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/spinup_actions.h"
#include "test/qemu/guest/spinup_disk.h"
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
// How many lines of the daemon's own log a window shows, and how wide.
constexpr size_t kLogLines = 4;
constexpr size_t kLogWidth = 120;

// The value of the test's command-line word --NAME=VALUE.
absl::StatusOr<std::string> Option(std::string_view name,
                                   std::string_view otherwise) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString("/proc/self/cmdline"));
  std::string prefix = absl::StrCat("--", name, "=");
  for (std::string_view word : absl::StrSplit(text, '\0')) {
    if (word.starts_with(prefix)) {
      return std::string(word.substr(prefix.size()));
    }
  }
  return std::string(otherwise);
}

absl::Status UnmountDcfs() {
  return RunCommand({"/bin/umount", std::string(kMnt)});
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
absl::StatusOr<std::string> LogLines(const DaemonMount *mount, size_t from) {
  if (mount == nullptr) return std::string();
  ASSIGN_OR_RETURN(std::string log, mount->Log());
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
  if (said.empty()) return std::string();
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
      : backing_(std::move(fs), std::move(atime), std::move(device),
                 std::string(kBackingDir)) {}

  absl::Status Run();
  const std::vector<Observed> &Results() const { return results_; }
  const std::string &Fs() const { return backing_.Fs(); }
  const std::string &Atime() const { return backing_.Atime(); }
  // "uml-tt" (a UML guest in virtual time), "uml" or "qemu": by the kernel's
  // command line and the disk's name (ubd under UML, vd under virtio-blk).
  absl::StatusOr<std::string_view> Platform() const {
    ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
    if (absl::StrContains(cmdline, "time-travel=")) return "uml-tt";
    return backing_.Name().starts_with("ubd") ? "uml" : "qemu";
  }

 private:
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

  BackingDisk backing_;
  std::unique_ptr<DaemonMount> mount_;
  void *mapping_ = nullptr;  // MapAFile's.
  // WriteHoldingTheRelease's: the one queues a closed file's last reference.
  std::pair<FileDescriptor, FileDescriptor> in_flight_;
  DaemonCounters daemon_;
  std::vector<Observed> results_;
  int number_ = 0;
  std::string cache_db_ = "/tmp/ratchet-cache/dcfs.db";
  std::string start_note_;
};

// That this platform's counter sees reads at all: with every cache dropped, a
// read of a file's data and a stat of an inode nobody has touched must each
// show reads. A "0 reads" row means something only if they do.
absl::Status Scenario::CheckColdReads() {
  constexpr std::string_view kData = "/src/d0/f0";
  constexpr std::string_view kInode = "/src/d1/f5";
  RETURN_IF_ERROR(backing_.Quiesce());
  RETURN_IF_ERROR(backing_.FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_data, backing_.Read());
  RETURN_IF_ERROR(ReadFileToString(kData).status());
  ASSIGN_OR_RETURN(Seen after_data, backing_.Read());
  RETURN_IF_ERROR(backing_.FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_inode, backing_.Read());
  RETURN_IF_ERROR(
      BackingFstatat(DirFd::kCwd, kInode, AT_SYMLINK_NOFOLLOW).status());
  ASSIGN_OR_RETURN(Seen after_inode, backing_.Read());
  uint64_t data_reads = Minus(after_data, before_data).reads;
  uint64_t inode_reads = Minus(after_inode, before_inode).reads;
  // And every inode of a directory of ten files and a subdirectory.
  RETURN_IF_ERROR(backing_.FlushBuffers());
  RETURN_IF_ERROR(DropCaches(true));
  ASSIGN_OR_RETURN(Seen before_walk, backing_.Read());
  RETURN_IF_ERROR(Walk("/src/d2"));
  ASSIGN_OR_RETURN(Seen after_walk, backing_.Read());
  absl::PrintF(
      "SPINUP-COLDREAD file data reads %d, inode stat reads %d, walk of a "
      "directory reads %d\n",
      data_reads, inode_reads, Minus(after_walk, before_walk).reads);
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
  if (quiet_start) RETURN_IF_ERROR(backing_.StartQuiesce());
  // With no daemon to receive FORGETs the kernel's inodes and dentries go
  // too: a start after a stop or a crash finds every cache cold, as after a
  // reboot.
  bool cold = mount_ == nullptr || !mount_->Running().ok();
  if (quiet_start) RETURN_IF_ERROR(backing_.FlushBuffersAtStart());
  RETURN_IF_ERROR(DropCaches(cold));
  const DaemonMount *was = mount_.get();
  size_t log_before = 0;
  if (was != nullptr) {
    ASSIGN_OR_RETURN(std::string prior_log, was->Log());
    log_before = prior_log.size();
  }
  ASSIGN_OR_RETURN(Seen before, backing_.Read());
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
  // The end: what the backing owes the disk is written now and counted here.
  if (end == End::kSync) RETURN_IF_ERROR(backing_.Quiesce());
  ASSIGN_OR_RETURN(Seen after, backing_.Read());
  if (end == End::kSync) RETURN_IF_ERROR(backing_.CheckClean());
  // A start made a new daemon, whose log is its own. Read outside [before,
  // after] so log inspection adds nothing inside the measured window.
  ASSIGN_OR_RETURN(
      std::string log_lines,
      LogLines(mount_.get(), mount_.get() == was ? log_before : 0));
  absl::StrAppend(&costs, std::exchange(start_note_, ""), log_lines);
  return Record(name, kind, end, Minus(after, before), std::move(costs));
}

// Puts a window's counts with the others, over the control of its end: the
// quiescence of a clean filesystem costs a request or two (ext4 sends a flush),
// and an unmount of one writes its superblocks.
absl::Status Scenario::Record(std::string_view name, Kind kind, End end,
                              const Seen &seen, std::string costs) {
  results_.push_back(
      backing_.Count(Name(name), kind, end, seen, std::move(costs)));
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
  ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = std::string(kBackingDir),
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
      return absl::OkStatus();
    }
  }
  return NotFoundErrorBuilder()
         << "no counter " << kBackingCalls << " in " << kCounters;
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
  RETURN_IF_ERROR(syscalls::sendmsg(in_flight_.first, byte, passed).status());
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
  RETURN_IF_ERROR(backing_.Open());
  RETURN_IF_ERROR(backing_.Mount());
  RETURN_IF_ERROR(Populate(kBackingDir));
  RETURN_IF_ERROR(Mkdir("/tmp/ratchet-cache"));
  RETURN_IF_ERROR(CountInto(std::string(kCounters)));
  // The quiet kernel's writeback, pinned for the run (guest/init sets it too;
  // the pin says so in the test).
  ASSIGN_OR_RETURN(QuietWriteback quiet, QuietWriteback::Pin());
  // xfs's timers, at their largest: the quiescence that follows arms them.
  std::vector<SysctlPin> pins;
  if (backing_.Fs() == "xfs") {
    ASSIGN_OR_RETURN(SysctlPin log_worker,
                     SysctlPin::Set(kXfsLogWorker, kXfsLogWorkerMax));
    pins.push_back(std::move(log_worker));
    ASSIGN_OR_RETURN(SysctlPin block_gc,
                     SysctlPin::Set(kXfsBlockGc, kXfsBlockGcMax));
    pins.push_back(std::move(block_gc));
  }
  RETURN_IF_ERROR(SayClocks("start"));
  RETURN_IF_ERROR(backing_.MeasureControls());
  RETURN_IF_ERROR(CheckColdReads());
  // The cold reads dirtied atimes: written, so that the first window starts
  // clean.
  RETURN_IF_ERROR(backing_.Quiesce());
  RETURN_IF_ERROR(backing_.Quiesce());
  backing_.ExpectClean(true);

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
    return window(
        what, kAwake, [&] { return Burst(kMnt, prefix, files); }, true);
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
        [this] { return backing_.Unmount(); }, false, End::kNone));
    return backing_.Remount();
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
        return backing_.Unmount();
      },
      false, End::kNone, /*quiet_start=*/false));
  RETURN_IF_ERROR(backing_.Remount());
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
          return BackingFstatat(DirFd::kCwd, kMnt, 0).status();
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
              BackingRenameat2(DirFd::kCwd, temporary, DirFd::kCwd, name, 0));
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
      "umount-backing-final", kAsleep, [this] { return backing_.Unmount(); },
      false, End::kNone));
  return SayClocks("end");
}

TEST(SpinupRatchetTest, EveryAsleepWindowIsAsTheTableSays) {
  ASSERT_OK_AND_ASSIGN(std::string fs, Option("fs", "ext4"));
  ASSERT_OK_AND_ASSIGN(std::string atime, Option("atime", "relatime"));
  ASSERT_OK_AND_ASSIGN(std::string backing, Option("backing", "/dev/vdc"));
  Scenario scenario(std::move(fs), std::move(atime), std::move(backing));
  ASSERT_THAT(scenario.Run(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(kTable));
  ASSERT_OK_AND_ASSIGN(Table table, ParseTable(text));
  ASSERT_OK_AND_ASSIGN(std::string_view platform, scenario.Platform());
  std::vector<std::string> problems = Judge(
      platform, scenario.Fs(), scenario.Atime(), scenario.Results(), table);
  EXPECT_TRUE(problems.empty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
