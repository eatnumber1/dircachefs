// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// After a power cut that leaves any state that the source's disk and the
// cache's may have at one instant, dcfs serves what the source has (rows F422
// and F4105).
//
// Both filesystems lie on dm-log-writes while a workload runs through dcfs.
// disk_history.h makes the states from the two logs and the trace of both
// disks. Each is written to a copy of the disks, both are mounted, dcfs is
// started over them as after a boot, and all that it serves is compared with
// the source as that recovered.
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep (BLKGETSIZE64)
#include <linux/loop.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/disk_history.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/shown_xattrs.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kSrc = "/src";
constexpr std::string_view kCacheDir = "/cache";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kImages = "/images";
constexpr std::string_view kBootId = "/proc/sys/kernel/random/boot_id";
constexpr std::string_view kCrashStates = "/test/data/crash_states";
constexpr std::string_view kTestutil = "/test/data/testutil";

// The marks between which the power is cut.
constexpr std::string_view kFrom = "from";
constexpr std::string_view kTo = "to";
// A sync point begins at the next request, and a write is done that came
// between two of its calls.
constexpr std::string_view kPointBegins = "point begins";
constexpr std::string_view kWrittenBetween = "written between";

// chosen: more than a workload writes, a log's data or a state's changes. The
// files are sparse, and take the memory of what is written alone.
constexpr off_t kImageBytes = off_t{512} << 20;
// chosen: many times the events of a workload. When it is full the rest is
// dropped, the last mark with it, so that a trace that lacks some is refused.
constexpr int kTraceKb = 8192;
// How many writes are combined freely at one cut (DiskHistory::States).
constexpr size_t kChoices = 4;
// chosen: enough of them to see what they share.
constexpr int kMostFailures = 3;

// A loop device over `file`, which is made `bytes` long.
absl::StatusOr<std::string> LoopOver(const std::string &file, off_t bytes) {
  ASSIGN_OR_RETURN(FileDescriptor image,
                   BackingOpenat(DirFd::kCwd, file, O_CREAT | O_RDWR, 0600));
  RETURN_IF_ERROR(BackingFtruncate(image, bytes));
  ASSIGN_OR_RETURN(FileDescriptor control,
                   BackingOpenat(DirFd::kCwd, "/dev/loop-control", O_RDWR));
  ASSIGN_OR_RETURN(int number, BackingIoctl<LOOP_CTL_GET_FREE>(control));
  std::string path = absl::StrCat("/dev/loop", number);
  ASSIGN_OR_RETURN(FileDescriptor loop,
                   BackingOpenat(DirFd::kCwd, path, O_RDWR));
  loop_config config = {};
  RETURN_IF_ERROR(ConfigureLoopDevice(loop, config, image));
  return path;
}

// A device-mapper table counts sectors of 512 bytes.
constexpr uint64_t kSectorBytes = 512;

absl::StatusOr<uint64_t> BytesOf(std::string_view device) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, device, O_RDONLY));
  uint64_t bytes = 0;
  RETURN_IF_ERROR(BackingIoctl<BLKGETSIZE64>(fd, &bytes).status());
  return bytes;
}

// Both disks' filesystem.
std::string_view Fstype() { return DCFS_BACKING_FSTYPE; }

// Commits only when asked: what a cut finds is the workload's.
std::string_view MountData() {
  if (Fstype() == "ext4") return "commit=2147483,no_prefetch_block_bitmaps";
  if (Fstype() == "btrfs") return "commit=2147483";
  return "";
}

// One of the two disks: recorded, then copies of it with a state each.
class PairDisk {
 public:
  // `device` has a new filesystem that nothing has mounted.
  static absl::StatusOr<PairDisk> Make(std::string_view name,
                                       std::string_view device,
                                       std::string_view mountpoint) {
    PairDisk disk;
    disk.name_ = name;
    disk.mountpoint_ = mountpoint;
    std::string raw = absl::StrCat("/dev/dcfs-scsi/", device);
    ASSIGN_OR_RETURN(uint64_t bytes, BytesOf(raw));
    disk.sectors_ = bytes / kSectorBytes;
    std::string base = absl::StrCat(kImages, "/", name, "-base");
    RETURN_IF_ERROR(
        RunCommand({std::string(kCrashStates), "copy-sparse", raw, base}));
    ASSIGN_OR_RETURN(disk.base_, LoopOver(base, static_cast<off_t>(bytes)));
    ASSIGN_OR_RETURN(
        disk.changes_,
        LoopOver(absl::StrCat(kImages, "/", name, "-changes"), kImageBytes));
    ASSIGN_OR_RETURN(
        disk.log_,
        LoopOver(absl::StrCat(kImages, "/", name, "-log"), kImageBytes));
    ASSIGN_OR_RETURN(DmDevice dm,
                     DmDevice::Create(name, disk.sectors_, "log-writes",
                                      absl::StrCat(raw, " ", disk.log_)));
    disk.dm_ = std::make_unique<DmDevice>(std::move(dm));
    return disk;
  }

  absl::StatusOr<DiskNumber> Number() const {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(dm_->path()));
    return DiskNumber{.major = major(st.st_rdev), .minor = minor(st.st_rdev)};
  }

  absl::Status Mount(uint64_t flags) const {
    return BackingMount(dm_->path().c_str(), mountpoint_,
                        std::string(Fstype()).c_str(), flags,
                        std::string(MountData()).c_str());
  }
  // Not lazily: the disk's next mount must read what is on it.
  absl::Status Unmount() const { return BackingUmount2(mountpoint_, 0); }

  absl::Status Remove() {
    RETURN_IF_ERROR(dm_->Remove());
    dm_.reset();
    if (under_ != nullptr) RETURN_IF_ERROR(under_->Remove());
    under_.reset();
    return absl::OkStatus();
  }

  // Records again, over the disk that a cut has left as `state`: from now on it
  // is what the disk had before the log began.
  absl::Status RecordOver(const DiskImage &durable, const DiskImage &state) {
    RETURN_IF_ERROR(Apply(base_, Difference(on_base_, durable)));
    RETURN_IF_ERROR(Apply(base_, Difference(durable, state)));
    on_base_.clear();
    ASSIGN_OR_RETURN(DmDevice under,
                     DmDevice::Create(absl::StrCat(name_, "-under"), sectors_,
                                      "snapshot", OverBase()));
    under_ = std::make_unique<DmDevice>(std::move(under));
    ASSIGN_OR_RETURN(DmDevice dm,
                     DmDevice::Create(name_, sectors_, "log-writes",
                                      absl::StrCat(under_->path(), " ", log_)));
    dm_ = std::make_unique<DmDevice>(std::move(dm));
    return absl::OkStatus();
  }

  // What the log has, once the recorded device is removed.
  absl::StatusOr<std::string> Log() const {
    std::string list = absl::StrCat(kImages, "/", name_, "-list");
    RETURN_IF_ERROR(RunCommand(
        {"/bin/sh", "-c",
         absl::StrCat(kCrashStates, " log-list ", log_, " >", list)}));
    return ReadFileToString(list);
  }

  // Makes the disk hold `state`. `durable`, which `state` and those after it
  // all have, is written once.
  absl::Status Hold(const DiskImage &durable, const DiskImage &state) {
    RETURN_IF_ERROR(Apply(base_, Difference(on_base_, durable)));
    on_base_ = durable;
    ASSIGN_OR_RETURN(DmDevice dm,
                     DmDevice::Create(name_, sectors_, "snapshot", OverBase()));
    dm_ = std::make_unique<DmDevice>(std::move(dm));
    return Apply(dm_->path(), Difference(durable, state));
  }

 private:
  PairDisk() = default;

  // A snapshot's table. N: the changes are forgotten with the device, and 8 is
  // their unit in sectors
  // (Documentation/admin-guide/device-mapper/snapshot.rst).
  std::string OverBase() const {
    return absl::StrCat(base_, " ", changes_, " N 8");
  }

  absl::Status Apply(const std::string &device,
                     const std::vector<std::string> &writes) const {
    if (writes.empty()) return absl::OkStatus();
    std::vector<std::string> argv = {std::string(kCrashStates), "log-apply",
                                     log_, device};
    argv.insert(argv.end(), writes.begin(), writes.end());
    return RunCommand(argv);
  }

  std::string name_;
  std::string mountpoint_;
  uint64_t sectors_ = 0;
  std::string base_;
  std::string changes_;
  std::string log_;
  DiskImage on_base_;
  // What a second recording lies on.
  absl_nullable std::unique_ptr<DmDevice> under_;
  absl_nullable std::unique_ptr<DmDevice> dm_;
};

// The access time of a regular file. Of a directory or a symlink dcfs keeps it
// in its cache alone (docs/limitations.md, "Access times and spin-ups").
std::optional<absl::Time> AccessTimeOf(std::string_view root,
                                       std::string_view path) {
  absl::StatusOr<struct statx> st =
      BackingStatx(DirFd::kCwd, absl::StrCat(root, "/", path),
                   AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS);
  if (!st.ok() || !S_ISREG(st->stx_mode)) return std::nullopt;
  return absl::FromUnixSeconds(st->stx_atime.tv_sec) +
         absl::Nanoseconds(st->stx_atime.tv_nsec);
}

struct ReadOnce {
  std::string_view path;
  // The access time from before the read.
  std::optional<absl::Time> before;
};

// What dcfs promises of `path` under `root` after a cut, but its data and its
// access time, or the error that says that it is not there. The blocks may lag
// behind delayed allocation (docs/limitations.md, "Access times and
// spin-ups"), so a difference in them alone may be that, and no fault.
std::string ShownOf(std::string_view root, std::string_view path) {
  std::string full = absl::StrCat(root, "/", path);
  absl::StatusOr<struct statx> st =
      BackingStatx(DirFd::kCwd, full, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS);
  if (!st.ok()) return ErrnoToErrorName(StatusToErrno(st.status()));
  auto time = [](const struct statx_timestamp &at) {
    return absl::StrCat(at.tv_sec, ".", at.tv_nsec);
  };
  std::string shown = absl::StrFormat(
      "mode %o links %d owner %d:%d ino %d size %d blocks %d mtime %s ctime %s",
      st->stx_mode, st->stx_nlink, st->stx_uid, st->stx_gid, st->stx_ino,
      st->stx_size, st->stx_blocks, time(st->stx_mtime), time(st->stx_ctime));
  if (S_ISLNK(st->stx_mode)) {
    constexpr size_t kLongest = 256;
    std::array<char, kLongest> target = {};
    absl::StatusOr<size_t> length =
        BackingReadlinkat(DirFd::kCwd, full, target.data(), target.size());
    absl::StrAppend(&shown, " to ",
                    length.ok() ? std::string(target.data(), *length)
                                : length.status().ToString());
    return shown;
  }
  absl::StatusOr<std::string> xattrs = ShownXattrs(full);
  absl::StrAppend(&shown, " ",
                  xattrs.ok() ? *xattrs : xattrs.status().ToString());
  return shown;
}

absl::Status Append(std::string_view path, size_t bytes) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_APPEND));
  std::string data(bytes, 'n');
  return BackingWrite(file, data.data(), data.size()).status();
}

absl::Status Syncfs(std::string_view dir) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingSyncfs(fd);
}

std::string Mnt(std::string_view path) { return absl::StrCat(kMnt, "/", path); }

absl::Status Rename(std::string_view from, std::string_view to) {
  return BackingRenameat2(DirFd::kCwd, Mnt(from), DirFd::kCwd, Mnt(to), 0);
}

// chosen: data in two blocks and a part of one.
constexpr size_t kSomeBytes = 9000;
constexpr size_t kOneBlock = 4096;
// chosen: files written before the sync point of WriteDuringASyncPoint, each a
// step of it. More than the requests that come before its commit there.
constexpr int kWrittenFiles = 16;

// In a directory where no name changes: a start after a cut forgets the names
// in one that has, and then looks at the files again.
std::string Written(int i) { return absl::StrCat("written/", i); }

// The directories that RecordAll makes. chosen: more than any workload has.
constexpr int kProofs = 20;
std::string Proof(int i) { return absl::StrCat("proof", i); }

// Every name that a workload has used: what is not there must not be served.
std::vector<std::string> Names() {
  std::vector<std::string> names = {
      ".",       "a",        "b",         "a/old",   "a/gone",    "a/moved",
      "b/moved", "a/new",    "b/over",    "a/link",  "a/dir",     "a/dir/in",
      "b/dir",   "b/dir/in", "a/symlink", "a/empty", "b/created", "written"};
  for (int i = 0; i < kProofs; ++i) names.push_back(Proof(i));
  for (int i = 0; i < kWrittenFiles; ++i) names.push_back(Written(i));
  return names;
}

absl::Status Mark(std::string_view mark) {
  return Write(TracefsPath("trace_marker"), mark);
}

// Requests in each of which a sync point under way takes a step.
absl::Status LetPointEnd() {
  // chosen: more than any point here has steps.
  constexpr int kRequests = 64;
  for (int i = 0; i < kRequests; ++i) {
    RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  }
  return absl::OkStatus();
}

absl::Status MakeTree() {
  for (std::string_view dir : {"a", "b", "written"}) {
    RETURN_IF_ERROR(Mkdir(Mnt(dir)));
  }
  std::string data(kSomeBytes, 'o');
  for (std::string_view file : {"a/old", "a/gone", "a/moved", "b/over"}) {
    RETURN_IF_ERROR(WriteFile(Mnt(file), data));
  }
  for (int i = 0; i < kWrittenFiles; ++i) {
    RETURN_IF_ERROR(WriteFile(Mnt(Written(i)), std::string(kOneBlock, 'o')));
  }
  return absl::OkStatus();
}

class PowerCutPairsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_.emplace(std::move(quiet));
    if (Fstype() == "xfs") {
      // The most it takes (Documentation/admin-guide/xfs.rst): two hours.
      ASSERT_THAT(
          WriteStringToFile("/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"),
          IsOk());
    }
    for (std::string_view dir : {kSrc, kCacheDir, kMnt, kImages}) {
      if (absl::Status made = Mkdir(dir); StatusToErrno(made) != EEXIST) {
        ASSERT_THAT(made, IsOk());
      }
    }
    ASSERT_THAT(BackingMount("images", kImages, "tmpfs", 0, "size=1g"), IsOk());
    ASSERT_THAT(NewBoot(), IsOk());
    ASSERT_THAT(
        BackingMount(BootIdFile().c_str(), kBootId, nullptr, MS_BIND, nullptr),
        IsOk());
  }

  static std::string BootIdFile() { return absl::StrCat(TestTmp(), "/boot"); }
  // The machine does not start again: dcfs reads another boot's id.
  absl::Status NewBoot() {
    return WriteFile(BootIdFile(), absl::StrCat("boot ", ++boots_, "\n"));
  }

  absl::Status StartDcfs() {
    ASSIGN_OR_RETURN(mount_,
                     StartDcfsMount({.source = std::string(kSrc),
                                     .mountpoint = std::string(kMnt),
                                     .cache_db = absl::StrCat(kCacheDir, "/db"),
                                     .flags = {"stderrthreshold=0"}}));
    return absl::OkStatus();
  }

  // dcfs records what the source has now of every name. The change after it
  // proves, on ext4, the commit of the sync point before it, whose rows go in
  // the requests that follow. Then the kernel writes the cache's disk, as it
  // may at any time, and the source's not.
  absl::Status RecordAll() {
    // The kernel forgets the files: until then a written one's attributes stay
    // unknown.
    RETURN_IF_ERROR(DropKernelCaches());
    for (const std::string &name : Names()) ShownOf(kMnt, name);
    RETURN_IF_ERROR(Mkdir(Mnt(Proof(proofs_++))));
    RETURN_IF_ERROR(LetPointEnd());
    return Syncfs(kCacheDir);
  }

  // A whole sync point. The kernel forgets the files first: it keeps the row of
  // a written one until then.
  static absl::Status SyncPoint() {
    RETURN_IF_ERROR(DropKernelCaches());
    return RunCommand({std::string(kTestutil), "sync-point", std::string(kMnt),
                       "--", "/bin/true"});
  }

  // How many of the source's files dcfs has open: a written one until its last
  // FORGET.
  absl::StatusOr<int> FilesHeld() const {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    ASSIGN_OR_RETURN(struct stat source, syscalls::stat(kSrc));
    std::string fds = absl::StrCat("/proc/", pid, "/fd");
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(fds));
    int held = 0;
    for (const std::string &name : names) {
      absl::StatusOr<struct stat> st =
          syscalls::stat(absl::StrCat(fds, "/", name));
      // dcfs may have closed it since the listing.
      if (StatusToErrno(st.status()) == ENOENT) continue;
      RETURN_IF_ERROR(st.status());
      if (S_ISREG(st->st_mode) && st->st_dev == source.st_dev) ++held;
    }
    return held;
  }

  // Has the kernel forget every file, and dcfs end the FORGETs. One drop of the
  // caches may leave them, and a FORGET is a request that nothing waits for.
  absl::Status ForgetFiles() {
    // chosen: far more than it takes.
    constexpr int kDrops = 64;
    int held = 0;
    for (int i = 0; i < kDrops; ++i) {
      RETURN_IF_ERROR(DropKernelCaches());
      RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
      ASSIGN_OR_RETURN(held, FilesHeld());
      if (held == 0) return absl::OkStatus();
    }
    return InternalErrorBuilder() << "dcfs still holds " << held << " files";
  }

  // Clears the rows of all that has changed, and makes both disks hold what
  // dcfs then knows. A point leaves the row of a file whose FORGET comes after
  // its beginning. Nothing may be open on the mount.
  absl::Status Settle() {
    RETURN_IF_ERROR(ForgetFiles());
    RETURN_IF_ERROR(SyncPoint());
    RETURN_IF_ERROR(RecordAll());
    return Syncfs(kSrc);
  }
  absl::Status SettledTree() {
    RETURN_IF_ERROR(MakeTree());
    return Settle();
  }

  absl::Status StartTrace() const {
    RETURN_IF_ERROR(NewInstance());
    RETURN_IF_ERROR(Write(TracefsPath("tracing_on"), "0"));
    RETURN_IF_ERROR(Write(TracefsPath("trace_clock"), "counter"));
    RETURN_IF_ERROR(Write(TracefsPath("options/overwrite"), "0"));
    RETURN_IF_ERROR(
        Write(TracefsPath("buffer_size_kb"), absl::StrCat(kTraceKb)));
    std::vector<std::string> devices;
    for (const PairDisk &disk : disks_) {
      ASSIGN_OR_RETURN(DiskNumber number, disk.Number());
      // MKDEV(major, minor), include/linux/kdev_t.h.
      constexpr int kMinorBits = 20;
      devices.push_back(
          absl::StrCat("dev == ", (number.major << kMinorBits) | number.minor));
    }
    for (std::string_view event :
         {"events/block/block_bio_queue", "events/block/block_bio_complete"}) {
      RETURN_IF_ERROR(Write(TracefsPath(absl::StrCat(event, "/filter")),
                            absl::StrJoin(devices, " || ")));
      RETURN_IF_ERROR(Write(TracefsPath(absl::StrCat(event, "/enable")), "1"));
    }
    return Write(TracefsPath("tracing_on"), "1");
  }

  // Records both disks from their first mount to their last unmount: `before`,
  // then `during` between the marks.
  absl::StatusOr<DiskHistory> Record(absl::FunctionRef<absl::Status()> before,
                                     absl::FunctionRef<absl::Status()> during) {
    ASSIGN_OR_RETURN(PairDisk source, PairDisk::Make("source", "sdc", kSrc));
    disks_.push_back(std::move(source));
    ASSIGN_OR_RETURN(PairDisk cache, PairDisk::Make("cache", "sdd", kCacheDir));
    disks_.push_back(std::move(cache));
    return RecordDisks(
        [&]() -> absl::Status {
          RETURN_IF_ERROR(StartDcfs());
          return before();
        },
        during);
  }

  // The same of the machine's next boot, after a cut that left `state`. dcfs is
  // for `during` to start.
  absl::StatusOr<DiskHistory> RecordAfter(
      const PairState &state, absl::FunctionRef<absl::Status()> during) {
    for (size_t i = 0; i < kPairDisks; ++i) {
      RETURN_IF_ERROR(disks_[i].RecordOver(state.durable[i], state.disks[i]));
    }
    return RecordDisks([&] { return NewBoot(); }, during);
  }

  absl::StatusOr<DiskHistory> RecordDisks(
      absl::FunctionRef<absl::Status()> before,
      absl::FunctionRef<absl::Status()> during) {
    RETURN_IF_ERROR(StartTrace());
    for (const PairDisk &disk : disks_) RETURN_IF_ERROR(disk.Mount(0));
    RETURN_IF_ERROR(before()) << "before the cuts";
    RETURN_IF_ERROR(Mark(kFrom));
    RETURN_IF_ERROR(during()) << "during the cuts";
    RETURN_IF_ERROR(Mark(kTo));
    // (`during` may have stopped it.)
    if (mount_ != nullptr) RETURN_IF_ERROR(mount_->Crash());
    mount_.reset();
    std::array<DiskNumber, kPairDisks> numbers;
    for (size_t i = 0; i < kPairDisks; ++i) {
      ASSIGN_OR_RETURN(numbers[i], disks_[i].Number());
      RETURN_IF_ERROR(disks_[i].Unmount());
    }
    RETURN_IF_ERROR(Mark("end"));
    RETURN_IF_ERROR(Write(TracefsPath("tracing_on"), "0"));
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(TracefsPath("trace")));
    std::array<std::string, kPairDisks> logs;
    for (size_t i = 0; i < kPairDisks; ++i) {
      RETURN_IF_ERROR(disks_[i].Remove());
      ASSIGN_OR_RETURN(logs[i], disks_[i].Log());
    }
    ASSIGN_OR_RETURN(DiskTrace trace, ParseDiskTrace(text, numbers));
    if (!trace.marks.contains("end")) {
      return InternalErrorBuilder() << "the trace was full before its end";
    }
    trace_ = trace;
    return DiskHistory::Make(std::move(trace), logs);
  }

  // Starts dcfs over the disks in `state`: OK if all that it serves is what the
  // source has.
  absl::Status Judge(const PairState &state) {
    for (size_t i = 0; i < kPairDisks; ++i) {
      RETURN_IF_ERROR(disks_[i].Hold(state.durable[i], state.disks[i]));
      // Looking at the trees must not change them.
      RETURN_IF_ERROR(disks_[i].Mount(MS_NOATIME));
    }
    RETURN_IF_ERROR(NewBoot());
    RETURN_IF_ERROR(StartDcfs());
    absl::Status judged = Compare();
    if (!judged.ok()) {
      ASSIGN_OR_RETURN(std::string log, mount_->Log());
      judged = absl::StatusBuilder(std::move(judged)) << "dcfs said:\n" << log;
    }
    RETURN_IF_ERROR(mount_->Crash());
    mount_.reset();
    for (PairDisk &disk : disks_) {
      RETURN_IF_ERROR(disk.Unmount());
      RETURN_IF_ERROR(disk.Remove());
    }
    return judged;
  }

  // `served` is what dcfs first said of `name`.
  absl::Status CompareAccessTime(std::string_view name,
                                 std::optional<absl::Time> served) {
    if (served == AccessTimeOf(kSrc, name)) return absl::OkStatus();
    if (just_read_.has_value() && just_read_->path == name &&
        served == just_read_->before) {
      ++older_times_;
      // The next open and close ends it.
      RETURN_IF_ERROR(ReadFileToString(Mnt(name)).status());
      served = AccessTimeOf(kMnt, name);
      if (served == AccessTimeOf(kSrc, name)) return absl::OkStatus();
    }
    auto shown = [](std::optional<absl::Time> time) {
      return time.has_value() ? absl::FormatTime(*time) : "none";
    };
    return InternalErrorBuilder()
           << name << " is served as accessed at " << shown(served)
           << " and was at " << shown(AccessTimeOf(kSrc, name));
  }

  absl::Status Compare() {
    // First what dcfs says: a look at the source tells it nothing, but one
    // through dcfs may.
    std::vector<std::string> names = Names();
    std::vector<std::string> served;
    std::vector<std::optional<absl::Time>> accessed;
    served.reserve(names.size());
    accessed.reserve(names.size());
    for (const std::string &name : names) {
      accessed.push_back(AccessTimeOf(kMnt, name));
      served.push_back(ShownOf(kMnt, name));
    }
    for (size_t i = 0; i < names.size(); ++i) {
      std::string has = ShownOf(kSrc, names[i]);
      if (served[i] != has) {
        return InternalErrorBuilder() << names[i] << " is served as\n  "
                                      << served[i] << "\nand is\n  " << has;
      }
      RETURN_IF_ERROR(CompareAccessTime(names[i], accessed[i]));
    }
    for (std::string_view name : synced_) {
      ASSIGN_OR_RETURN(struct stat st,
                       syscalls::stat(absl::StrCat(kSrc, "/", name)));
      if (std::cmp_not_equal(st.st_size, kSomeBytes)) {
        return InternalErrorBuilder()
               << name << " was synced, and has " << st.st_size << " bytes";
      }
    }
    return CompareTrees(kMnt, kSrc);
  }

  // Cuts the power at every point of `during`.
  void CutThroughout(absl::FunctionRef<absl::Status()> before,
                     absl::FunctionRef<absl::Status()> during) {
    ASSERT_OK_AND_ASSIGN(DiskHistory history, Record(before, during));
    CutBetween(history, kFrom, kTo);
  }

  // Cuts it at every point between two marks.
  void CutBetween(const DiskHistory &history, std::string_view from,
                  std::string_view to) {
    ASSERT_OK_AND_ASSIGN(std::vector<PairState> states,
                         history.States(from, to, kChoices));
    LOG(INFO) << states.size() << " states";
    EXPECT_GT(states.size(), 1U);
    int failures = 0;
    for (const PairState &state : states) {
      absl::Status judged = Judge(state);
      if (judged.ok()) continue;
      ADD_FAILURE() << "cut after event " << state.cut
                    << ", with these of the source's writes that were not "
                       "durable: "
                    << absl::StrJoin(
                           Difference(state.durable[0], state.disks[0]), " ")
                    << "; and of the cache's: "
                    << absl::StrJoin(
                           Difference(state.durable[1], state.disks[1]), " ")
                    << "\n"
                    << judged;
      ASSERT_LT(++failures, kMostFailures) << "no more states are judged";
    }
  }

  std::optional<QuietWriteback> quiet_;
  // The source's, and the cache's.
  std::vector<PairDisk> disks_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  DiskTrace trace_;
  // Files of kSomeBytes that the source must have after a cut.
  std::vector<std::string_view> synced_;
  // A file that dcfs may serve with its access time from before a read: a cut
  // can lose the mark that its opening left in the cache, which no sync had
  // made durable (formal/limitations/atime_power_loss_while_open.cfg).
  std::optional<ReadOnce> just_read_;
  // How often it has.
  int older_times_ = 0;
  int boots_ = 0;
  int proofs_ = 0;
};

absl::Status SetXattr(std::string_view path) {
  constexpr std::array<uint8_t, 3> kValue = {'v', 'a', 'l'};
  return BackingSetxattr(path, "user.x", kValue, 0);
}

// Every kind of change of a name and of an object's attributes. Each can follow
// those before it.
enum class Change {
  kCreate,
  kRenameFile,
  kUnlink,
  kMkdir,
  kCreateInNew,
  kLink,
  kRenameDirectory,
  kRenameOver,
  kSymlink,
  kChmod,
  kSetXattr,
  kTruncate,
  kCreateAgain,
  kUnlinkLink,
};
constexpr std::array kChangesOfNames = {
    Change::kCreate, Change::kRenameFile,  Change::kUnlink,
    Change::kMkdir,  Change::kCreateInNew, Change::kLink};
constexpr std::array kMoreChanges = {
    Change::kRenameDirectory, Change::kRenameOver, Change::kSymlink,
    Change::kChmod,           Change::kSetXattr,   Change::kTruncate,
    Change::kCreateAgain,     Change::kUnlinkLink};

absl::Status Do(Change change) {
  switch (change) {
    case Change::kCreate:
      return WriteFile(Mnt("a/new"), std::string(kSomeBytes, 'n'));
    case Change::kRenameFile:
      return Rename("a/moved", "b/moved");
    case Change::kUnlink:
      return BackingUnlinkat(DirFd::kCwd, Mnt("a/gone"), 0);
    case Change::kMkdir:
      return Mkdir(Mnt("a/dir"));
    case Change::kCreateInNew:
      return WriteFile(Mnt("a/dir/in"), "in");
    case Change::kLink:
      return BackingLinkat(DirFd::kCwd, Mnt("a/old"), DirFd::kCwd,
                           Mnt("a/link"), 0);
    case Change::kRenameDirectory:
      return Rename("a/dir", "b/dir");
    case Change::kRenameOver:
      return Rename("a/new", "b/over");
    case Change::kSymlink:
      return BackingSymlinkat("old", DirFd::kCwd, Mnt("a/symlink"));
    case Change::kChmod:
      return BackingFchmodat(DirFd::kCwd, Mnt("a/old"), S_IRUSR | S_IWUSR, 0);
    case Change::kSetXattr:
      return SetXattr(Mnt("a/old"));
    case Change::kTruncate:
      return BackingTruncate(Mnt("b/moved"), kOneBlock);
    case Change::kCreateAgain:
      return WriteFile(Mnt("a/gone"), "again");
    case Change::kUnlinkLink:
      return BackingUnlinkat(DirFd::kCwd, Mnt("a/link"), 0);
  }
}

absl::Status Do(std::span<const Change> changes) {
  for (Change change : changes) RETURN_IF_ERROR(Do(change));
  return absl::OkStatus();
}

TEST_F(PowerCutPairsTest, ChangesOnBothSidesOfASyncPoint) {
  CutThroughout([&] { return SettledTree(); },
                [&]() -> absl::Status {
                  RETURN_IF_ERROR(Do(kChangesOfNames));
                  RETURN_IF_ERROR(SyncPoint());
                  RETURN_IF_ERROR(RecordAll());
                  RETURN_IF_ERROR(Do(kMoreChanges));
                  return RecordAll();
                });
}

// A file written after a sync point has written it out, and before the commit
// (row F3233): dcfs serves requests between the two.
absl::Status WriteDuringASyncPoint() {
  for (int i = 0; i < kWrittenFiles; ++i) {
    RETURN_IF_ERROR(Append(Mnt(Written(i)), kOneBlock));
  }
  RETURN_IF_ERROR(DropKernelCaches());
  // A point begins after the next request that dcfs serves by the new setting,
  // and no other after it. Each written file is a step of it, which waits for
  // the disk.
  constexpr std::string_view kExpiry = "/proc/sys/vm/dirty_expire_centisecs";
  ASSIGN_OR_RETURN(std::string expiry, ReadFileToString(kExpiry));
  RETURN_IF_ERROR(WriteStringToFile(kExpiry, "0"));
  // This process runs whenever it can, before the daemon, so that it writes as
  // soon as the point has written out the first file (sched(7)).
  RETURN_IF_ERROR(syscalls::sched_setscheduler(0, SCHED_FIFO, 1));
  absl::Cleanup as_before = [] {
    EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_OTHER, 0), IsOk());
  };
  RETURN_IF_ERROR(Mark(kPointBegins));
  // dcfs may have looked for a new setting just before this one came, and then
  // serves the first request by the old one. It looks again before the second.
  for (int i = 0; i < 2; ++i) {
    RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  }
  RETURN_IF_ERROR(WriteStringToFile(kExpiry, expiry));
  RETURN_IF_ERROR(Append(Mnt(Written(0)), kSomeBytes));
  // The kernel forgets the file before the commit too: that is the last change
  // of a written one, and a later one would keep its row.
  RETURN_IF_ERROR(DropKernelCaches());
  RETURN_IF_ERROR(Mark(kWrittenBetween));
  return LetPointEnd();
}

TEST_F(PowerCutPairsTest, AWriteWhileASyncPointRuns) {
  CutThroughout([&] { return SettledTree(); },
                [&]() -> absl::Status {
                  RETURN_IF_ERROR(WriteDuringASyncPoint());
                  RETURN_IF_ERROR(RecordAll());
                  return RecordAll();
                });
  // The write came between: before it the point wrote the source's disk and
  // did not commit, and after it did. (On xfs no commit is for all: each file
  // has an fsync of its own, and the first one's came before.)
  auto source_has = [&](std::string_view from, std::string_view to,
                        bool flush) {
    auto first = trace_.events.begin();
    return std::any_of(first + static_cast<ptrdiff_t>(trace_.marks.at(from)),
                       first + static_cast<ptrdiff_t>(trace_.marks.at(to)),
                       [flush](const DiskEvent &event) {
                         return event.disk == 0 && event.preflush == flush;
                       });
  };
  EXPECT_TRUE(source_has(kPointBegins, kWrittenBetween, /*flush=*/false));
  EXPECT_EQ(source_has(kPointBegins, kWrittenBetween, /*flush=*/true),
            Fstype() == "xfs");
  EXPECT_TRUE(source_has(kWrittenBetween, kTo, /*flush=*/true));
}

// The kernel commits the source at any time, and need not write the cache then:
// that a change is under way must be durable in the cache before the source
// changes. Each change comes when no row stands for what it changes.
class SourceAheadTest : public PowerCutPairsTest {
 protected:
  void CutAfterEach(std::span<const Change> earlier,
                    std::span<const Change> changes) {
    auto before = [](size_t i) { return absl::StrCat("before ", i); };
    auto after = [](size_t i) { return absl::StrCat("after ", i); };
    ASSERT_OK_AND_ASSIGN(DiskHistory history,
                         Record(
                             [&]() -> absl::Status {
                               RETURN_IF_ERROR(MakeTree());
                               RETURN_IF_ERROR(Do(earlier));
                               return Settle();
                             },
                             [&]() -> absl::Status {
                               for (size_t i = 0; i < changes.size(); ++i) {
                                 RETURN_IF_ERROR(Mark(before(i)));
                                 RETURN_IF_ERROR(Do(changes[i]));
                                 RETURN_IF_ERROR(Syncfs(kSrc));
                                 RETURN_IF_ERROR(Mark(after(i)));
                                 RETURN_IF_ERROR(Settle());
                               }
                               return absl::OkStatus();
                             }));
    for (size_t i = 0; i < changes.size(); ++i) {
      SCOPED_TRACE(absl::StrCat("change ", i));
      ASSERT_NO_FATAL_FAILURE(CutBetween(history, before(i), after(i)));
    }
  }
};

TEST_F(SourceAheadTest, AChangeOfNamesIsMarkedFirst) {
  CutAfterEach({}, kChangesOfNames);
}

TEST_F(SourceAheadTest, AChangeOfWhatHasChangedIsMarkedFirst) {
  CutAfterEach(kChangesOfNames, kMoreChanges);
}

// An orderly stop syncs the cache and not the source: after a cut, its mark of
// a clean end must not stand for changes that the source has lost.
TEST_F(PowerCutPairsTest, AnOrderlyStop) {
  CutThroughout([&] { return SettledTree(); },
                [&]() -> absl::Status {
                  RETURN_IF_ERROR(Do(kChangesOfNames));
                  RETURN_IF_ERROR(SyncPoint());
                  RETURN_IF_ERROR(Do(kMoreChanges));
                  RETURN_IF_ERROR(RecordAll());
                  RETURN_IF_ERROR(mount_->Unmount());
                  mount_.reset();
                  return Syncfs(kCacheDir);
                });
}

// The power is cut again while dcfs recovers from a cut, or in its first sync
// point after that: the first cut left the source or the cache ahead.
enum class Ahead { kSource, kCache };
class SecondCutTest : public PowerCutPairsTest {
 protected:
  void CutTwice(Ahead is) {
    ASSERT_OK_AND_ASSIGN(DiskHistory first,
                         Record([&] { return SettledTree(); },
                                [&]() -> absl::Status {
                                  RETURN_IF_ERROR(Do(kChangesOfNames));
                                  RETURN_IF_ERROR(Settle());
                                  RETURN_IF_ERROR(Do(kMoreChanges));
                                  return is == Ahead::kSource ? Syncfs(kSrc)
                                                              : RecordAll();
                                }));
    // The disk that is behind has lost what was not durable.
    PairState left;
    for (size_t i = 0; i < kPairDisks; ++i) {
      using enum DiskHistory::Volatile;
      bool ahead = (i == 0) == (is == Ahead::kSource);
      ASSERT_OK_AND_ASSIGN(left.durable[i], first.At(i, kTo, kLost));
      ASSERT_OK_AND_ASSIGN(left.disks[i],
                           first.At(i, kTo, ahead ? kKept : kLost));
    }
    ASSERT_OK_AND_ASSIGN(
        DiskHistory second, RecordAfter(left, [&]() -> absl::Status {
          RETURN_IF_ERROR(StartDcfs());
          RETURN_IF_ERROR(RecordAll());
          // Those that can follow either.
          constexpr std::array kLater = {Change::kChmod, Change::kSetXattr,
                                         Change::kCreateAgain};
          RETURN_IF_ERROR(Do(kLater));
          RETURN_IF_ERROR(SyncPoint());
          return RecordAll();
        }));
    CutBetween(second, kFrom, kTo);
  }
};

TEST_F(SecondCutTest, OfARecoveryWithTheSourceAhead) {
  CutTwice(Ahead::kSource);
}

TEST_F(SecondCutTest, OfARecoveryWithTheCacheAhead) { CutTwice(Ahead::kCache); }

absl::Status Fsync(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, Mnt(path), O_RDONLY));
  return BackingFsync(fd);
}

// A program's fsync through dcfs, of a new file and of a directory that a file
// was moved to: from its return on, each cut leaves them.
TEST_F(PowerCutPairsTest, WhatAProgramSyncedIsKept) {
  constexpr std::string_view kFileSynced = "file synced";
  constexpr std::string_view kDirectorySynced = "directory synced";
  ASSERT_OK_AND_ASSIGN(DiskHistory history,
                       Record([&] { return SettledTree(); },
                              [&]() -> absl::Status {
                                RETURN_IF_ERROR(Do(Change::kCreate));
                                RETURN_IF_ERROR(Fsync("a/new"));
                                RETURN_IF_ERROR(Mark(kFileSynced));
                                RETURN_IF_ERROR(Do(Change::kRenameFile));
                                RETURN_IF_ERROR(Fsync("b"));
                                RETURN_IF_ERROR(Mark(kDirectorySynced));
                                RETURN_IF_ERROR(RecordAll());
                                RETURN_IF_ERROR(Do(Change::kUnlink));
                                RETURN_IF_ERROR(SyncPoint());
                                return RecordAll();
                              }));
  ASSERT_NO_FATAL_FAILURE(CutBetween(history, kFrom, kFileSynced));
  synced_ = {"a/new"};
  ASSERT_NO_FATAL_FAILURE(CutBetween(history, kFileSynced, kDirectorySynced));
  synced_ = {"a/new", "b/moved"};
  CutBetween(history, kDirectorySynced, kTo);
}

absl::Status MoveAccessTime(ReadOnce &file) {
  file.before = AccessTimeOf(kSrc, file.path);
  RETURN_IF_ERROR(ReadFileToString(Mnt(file.path)).status());
  if (AccessTimeOf(kSrc, file.path) != file.before) return absl::OkStatus();
  return InternalErrorBuilder()
         << "the read of " << file.path << " moved nothing";
}

// A read moves a file's access time on the source, which may commit it before
// the cache's disk has dcfs's mark, or after.
TEST_F(PowerCutPairsTest, AReadMovesAnAccessTime) {
  constexpr std::string_view kFirstMarked = "first marked";
  constexpr std::string_view kSecondMarked = "second marked";
  ReadOnce first = {.path = "a/old", .before = std::nullopt};
  ReadOnce second = {.path = "b/over", .before = std::nullopt};
  ASSERT_OK_AND_ASSIGN(DiskHistory history,
                       Record([&] { return SettledTree(); },
                              [&]() -> absl::Status {
                                RETURN_IF_ERROR(MoveAccessTime(first));
                                RETURN_IF_ERROR(RecordAll());
                                RETURN_IF_ERROR(Mark(kFirstMarked));
                                RETURN_IF_ERROR(MoveAccessTime(second));
                                RETURN_IF_ERROR(Syncfs(kSrc));
                                RETURN_IF_ERROR(RecordAll());
                                RETURN_IF_ERROR(Mark(kSecondMarked));
                                RETURN_IF_ERROR(SyncPoint());
                                return RecordAll();
                              }));
  just_read_ = first;
  ASSERT_NO_FATAL_FAILURE(CutBetween(history, kFrom, kFirstMarked));
  older_times_ = 0;
  just_read_ = second;
  ASSERT_NO_FATAL_FAILURE(CutBetween(history, kFirstMarked, kSecondMarked));
  // Or the allowance is no longer needed.
  EXPECT_GT(older_times_, 0);
  just_read_.reset();
  CutBetween(history, kSecondMarked, kTo);
}

// A program stores through a mapping whose file it has closed, before a sync
// point and after it: no request tells dcfs.
TEST_F(PowerCutPairsTest, StoresThroughAMappingAcrossASyncPoint) {
  CutThroughout(
      [&] { return SettledTree(); },
      [&]() -> absl::Status {
        void *mapping = nullptr;
        {
          ASSIGN_OR_RETURN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, Mnt(Written(0)), O_RDWR));
          ASSIGN_OR_RETURN(mapping, syscalls::mmap(nullptr, kOneBlock,
                                                   PROT_READ | PROT_WRITE,
                                                   MAP_SHARED, file, 0));
        }
        absl::Cleanup unmap = [mapping] {
          EXPECT_THAT(syscalls::munmap(mapping, kOneBlock), IsOk());
        };
        auto *stored = static_cast<volatile std::byte *>(mapping);
        *stored = std::byte{1};
        RETURN_IF_ERROR(SyncPoint());
        RETURN_IF_ERROR(RecordAll());
        *stored = std::byte{2};
        RETURN_IF_ERROR(Syncfs(kSrc));
        std::move(unmap).Invoke();
        RETURN_IF_ERROR(Settle());
        return absl::OkStatus();
      });
}

// The test sees a pair of no one instant: the cache's disk as it was at the
// end, and the source's as it was at the start.
TEST_F(PowerCutPairsTest, TheCacheAheadOfTheSourceIsSeen) {
  ASSERT_OK_AND_ASSIGN(DiskHistory history,
                       Record([&] { return SettledTree(); },
                              [&]() -> absl::Status {
                                RETURN_IF_ERROR(Do(kChangesOfNames));
                                RETURN_IF_ERROR(SyncPoint());
                                return RecordAll();
                              }));
  using enum DiskHistory::Volatile;
  ASSERT_OK_AND_ASSIGN(DiskImage source, history.At(0, kFrom, kKept));
  ASSERT_OK_AND_ASSIGN(DiskImage cache, history.At(1, kTo, kKept));
  EXPECT_THAT(Judge({.durable = {source, cache}, .disks = {source, cache}}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("is served as")));
}

}  // namespace
}  // namespace dcfs
