// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measurement protocol: docs/plan/notes/sync-point-counts-2026-11-07.md, S4.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/backing_filesystem.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_reader.h"
#include "test/qemu/guest/sync_point_counts.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

// Workload sizes from the measurement note, S4.1. The trace buffer is a
// capacity, not a deciding measure: loss is checked before parsing every run.
constexpr uint64_t kClientPages = 1024;
constexpr size_t kPageBytes = 4096;
constexpr int kTraceKb = 65536;
constexpr std::string_view kMount = "/sync-point";
constexpr std::string_view kDevice = "/dev/vdb";
constexpr std::string_view kInstance = "sync_point_cost";
// Descriptors outside the directory set: client, root, tracefs and harness.
constexpr rlim_t kDescriptorMargin = 64;
// The kprobe_events group of this benchmark's dynamic events.
constexpr std::string_view kProbeGroup = "dcfs_sp";

absl::Status RaiseDescriptorLimit(size_t directories) {
  // The window keeps every directory open (measurement note S4.1). Allow
  // another 64 descriptors for the client, root, tracefs and guest harness.
  rlim_t required = directories + kDescriptorMargin;
  ASSIGN_OR_RETURN(auto text, ReadFileToString("/proc/sys/fs/nr_open"));
  rlim_t nr_open = 0;
  if (!absl::SimpleAtoi(text, &nr_open)) {
    return InvalidArgumentErrorBuilder() << "invalid fs.nr_open: " << text;
  }
  // Documentation/admin-guide/sysctl/fs.rst:133, nr_open (Linux v7.3-rc7).
  if (nr_open < required) {
    RETURN_IF_ERROR(Write("/proc/sys/fs/nr_open", absl::StrCat(required)))
        << "required RLIMIT_NOFILE=" << required << " fs.nr_open=" << nr_open;
  }
  ASSIGN_OR_RETURN(auto limits, syscalls::getrlimit(RLIMIT_NOFILE));
  limits.rlim_cur = std::max(limits.rlim_cur, required);
  limits.rlim_max = std::max(limits.rlim_max, required);
  RETURN_IF_ERROR(syscalls::setrlimit(RLIMIT_NOFILE, limits))
      << "required RLIMIT_NOFILE=" << required << " soft=" << limits.rlim_cur
      << " hard=" << limits.rlim_max << " fs.nr_open=" << nr_open;
  return absl::OkStatus();
}

// The options the runner formats an xfs with: the comma list of the
// dcfs_xfs_mkfs= word of the kernel command line (xfs_mkfs_options.bzl).
absl::StatusOr<std::vector<std::string>> XfsMkfsOptions() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  constexpr std::string_view kWord = "dcfs_xfs_mkfs=";
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, kWord)) {
      return std::vector<std::string>(
          absl::StrSplit(word, ',', absl::SkipEmpty()));
    }
  }
  return NotFoundErrorBuilder()
         << "No " << kWord << " on the kernel command line: " << cmdline;
}

absl::Status Format(SyncFilesystem filesystem) {
  std::vector<std::string> command = {
      "/opt/fstools/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
      "--library-path",
      "/opt/fstools/usr/lib/x86_64-linux-gnu:/opt/fstools/usr/lib"};
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      // The default 64 MiB journal leaked a commit at 10,000 mutations.
      // fs/jbd2/journal.c:1411, jbd2_journal_get_max_txn_bufs (Linux v7.3-rc7)
      // scales the transaction capacity with journal size; S4.3 still checks
      // it.
      command.insert(command.end(), {"/opt/fstools/usr/sbin/mke2fs", "-t",
                                     "ext4", "-F", "-J", "size=256", "-E",
                                     "lazy_itable_init=0,lazy_journal_init=0"});
      break;
    case SyncFilesystem::kXfs: {
      command.emplace_back("/opt/fstools/usr/sbin/mkfs.xfs");
      command.emplace_back("-f");
      ASSIGN_OR_RETURN(std::vector<std::string> options, XfsMkfsOptions());
      command.insert(command.end(), options.begin(), options.end());
      command.emplace_back("-l");
      command.emplace_back("size=256m");
      command.emplace_back("-d");
      command.emplace_back("size=2g");
      break;
    }
    case SyncFilesystem::kBtrfs:
      // The whole disk (512 GiB, sparse): btrfs reclaims metadata space in
      // the background once reservations pass a sixteenth of what is free
      // (fs/btrfs/space-info.c, need_preemptive_reclaim, Linux v6.18), which
      // 10,000 creations do on a small disk, in or out of the sync window as
      // the worker is scheduled.
      command.insert(command.end(), {"/opt/fstools/usr/sbin/mkfs.btrfs", "-f"});
      break;
  }
  command.emplace_back(kDevice);
  if (filesystem == SyncFilesystem::kExt4) command.emplace_back("2G");
  return RunCommand(command);
}

std::string_view FilesystemName(SyncFilesystem filesystem) {
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      return "ext4";
    case SyncFilesystem::kXfs:
      return "xfs";
    case SyncFilesystem::kBtrfs:
      return "btrfs";
  }
  return "unknown";
}

// The commit interval of a right-after cell: no timer commit in it.
constexpr int kLongCommitSeconds = 3600;
// The interval of a written-back cell, set at its mount and never changed
// (ext4's and btrfs's `commit=`; xfs's log worker by the sysctl): the
// filesystem commits what the change left by its own timer.
constexpr int kShortCommitSeconds = 1;
constexpr std::string_view kXfsWorkerSysctl =
    "/proc/sys/fs/xfs/xfssyncd_centisecs";
constexpr std::string_view kXfsWorkerLong = "720000";
constexpr std::string_view kXfsWorkerShort = "100";

absl::Status Mount(SyncFilesystem filesystem, int commit_seconds) {
  std::string type(FilesystemName(filesystem));
  std::string options;
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      options =
          absl::StrCat("commit=", commit_seconds,
                       ",noinit_itable,no_prefetch_block_bitmaps,nodiscard");
      break;
    case SyncFilesystem::kXfs:
      // The log worker's period is the sysctl at the time it is queued, which
      // the mount does.
      RETURN_IF_ERROR(
          Write(kXfsWorkerSysctl, commit_seconds == kLongCommitSeconds
                                      ? kXfsWorkerLong
                                      : kXfsWorkerShort));
      options = "nodiscard";
      break;
    case SyncFilesystem::kBtrfs:
      options = absl::StrCat("commit=", commit_seconds, ",nodiscard");
      break;
  }
  std::string device(kDevice);
  return BackingMount(device.c_str(), kMount, type.c_str(), 0, options.c_str());
}

absl::Status Create(const FileDescriptor &directory, std::string_view name) {
  return BackingOpenat(DirFd(directory), name, O_CREAT | O_EXCL | O_RDWR,
                       kFileMode)
      .status();
}

// A kernel file handle with room for the biggest one (what dcfs keeps per
// inode: dcfs/file_handle.cc, NameToHandle).
class Handle {
 public:
  Handle() : storage_{.raw = {}} {
    storage_.header.handle_bytes = MAX_HANDLE_SZ;
  }
  file_handle &Raw() { return storage_.header; }
  const file_handle &Raw() const { return storage_.header; }

 private:
  // The header and the room after it, which f_handle (a flexible array) uses.
  union Storage {
    file_handle header;
    std::array<char, sizeof(file_handle) + MAX_HANDLE_SZ> raw;
  };
  Storage storage_;
};

absl::StatusOr<Handle> HandleOf(const FileDescriptor &directory,
                                std::string_view name) {
  Handle handle;
  int mount_id = 0;
  RETURN_IF_ERROR(
      BackingNameToHandleAt(DirFd(directory), name, handle.Raw(), mount_id));
  return handle;
}

// What dcfs does to sync an inode it knows by handle: open it by its handle,
// fsync it, close it (dcfs/backing.cc, OpenNode and FsyncFd).
absl::Status FsyncByHandle(const FileDescriptor &mount, const Handle &handle) {
  ASSIGN_OR_RETURN(auto fd,
                   BackingOpenByHandleAt(mount, handle.Raw(), O_RDONLY));
  return BackingFsync(fd);
}

constexpr std::string_view kFilesDirectory = "files";
// One page, "a few KiB".
constexpr size_t kFileBytes = kPageBytes;

struct Workload {
  FileDescriptor root;
  FileDescriptor client;
  std::vector<FileDescriptor> directories;
  // The file shapes: the directory, and the handles of its files.
  FileDescriptor files_directory;
  Handle files_directory_handle;
  std::vector<Handle> files;
};

size_t Count(const SyncCase &spec) {
  return spec.shape == SyncShape::kDirectories ? spec.directories : spec.files;
}

std::string FileName(size_t i) { return absl::StrCat("file-", i); }

absl::Status CreateFile(const FileDescriptor &directory, std::string_view name,
                        char fill) {
  ASSIGN_OR_RETURN(auto fd,
                   BackingOpenat(DirFd(directory), name,
                                 O_CREAT | O_EXCL | O_WRONLY, kFileMode));
  std::string data(kFileBytes, fill);
  ASSIGN_OR_RETURN(size_t written,
                   BackingPwrite(fd, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short file write";
  }
  return absl::OkStatus();
}

absl::Status BaselineFiles(const SyncCase &spec, Workload &work) {
  RETURN_IF_ERROR(BackingMkdirat(DirFd(work.root), kFilesDirectory, kDirMode));
  ASSIGN_OR_RETURN(
      work.files_directory,
      BackingOpenat(DirFd(work.root), kFilesDirectory, O_DIRECTORY));
  ASSIGN_OR_RETURN(work.files_directory_handle,
                   HandleOf(work.root, kFilesDirectory));
  if (spec.shape == SyncShape::kChmodFiles) {
    for (size_t i = 0; i < spec.files; ++i) {
      RETURN_IF_ERROR(CreateFile(work.files_directory, FileName(i), 'a'));
      ASSIGN_OR_RETURN(auto handle,
                       HandleOf(work.files_directory, FileName(i)));
      work.files.push_back(handle);
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<Workload> Baseline(const SyncCase &spec) {
  Workload work;
  ASSIGN_OR_RETURN(work.root, BackingOpenat(DirFd::kCwd, kMount, O_DIRECTORY));
  if (spec.shape != SyncShape::kDirectories) {
    RETURN_IF_ERROR(BaselineFiles(spec, work));
    RETURN_IF_ERROR(BackingSyncfs(work.root));
    return work;
  }
  ASSIGN_OR_RETURN(work.client, BackingOpenat(DirFd(work.root), "client",
                                              O_CREAT | O_RDWR, kFileMode));
  std::string data(kClientPages * kPageBytes, 'a');
  ASSIGN_OR_RETURN(size_t written,
                   BackingPwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short baseline write";
  }
  for (size_t i = 0; i < spec.directories; ++i) {
    std::string name = absl::StrCat("dir-", i);
    RETURN_IF_ERROR(BackingMkdirat(DirFd(work.root), name, kDirMode));
    ASSIGN_OR_RETURN(auto directory,
                     BackingOpenat(DirFd(work.root), name, O_DIRECTORY));
    work.directories.push_back(std::move(directory));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(Create(first, "unlink"));
    RETURN_IF_ERROR(
        BackingLinkat(DirFd(first), "unlink", DirFd(first), "kept", 0));
    RETURN_IF_ERROR(Create(first, "rename"));
  }
  RETURN_IF_ERROR(BackingSyncfs(work.root));
  return work;
}

absl::Status DirtyFiles(const SyncCase &spec, Workload &work) {
  for (size_t i = 0; i < spec.files; ++i) {
    if (spec.shape == SyncShape::kNewFiles) {
      RETURN_IF_ERROR(CreateFile(work.files_directory, FileName(i), 'b'));
      ASSIGN_OR_RETURN(auto handle,
                       HandleOf(work.files_directory, FileName(i)));
      work.files.push_back(handle);
    } else {
      RETURN_IF_ERROR(
          BackingFchmodat(DirFd(work.files_directory), FileName(i), 0640, 0));
    }
  }
  return absl::OkStatus();
}

absl::Status Dirty(const SyncCase &spec, Workload &work) {
  if (spec.shape != SyncShape::kDirectories) return DirtyFiles(spec, work);
  for (const auto &directory : work.directories) {
    RETURN_IF_ERROR(Create(directory, "created"));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(BackingUnlinkat(DirFd(first), "unlink", 0));
    RETURN_IF_ERROR(
        BackingRenameat2(DirFd(first), "rename", DirFd(first), "renamed", 0));
  }
  std::string data(kClientPages * kPageBytes, 'b');
  ASSIGN_OR_RETURN(size_t written,
                   BackingPwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short dirty write";
  }
  return absl::OkStatus();
}

// Appends one command to kprobe_events: an O_TRUNC open would release every
// probe, including one another instance's enabled event still holds
// (kernel/trace/trace_dynevent.c:201, dyn_events_release_all, Linux v6.18; the
// recorder note's EBUSY).
absl::Status AppendProbe(std::string_view command) {
  ASSIGN_OR_RETURN(
      auto fd,
      BackingOpenat(DirFd::kCwd, absl::StrCat(kTracing, "/kprobe_events"),
                    O_WRONLY | O_APPEND, kFileMode));
  RETURN_IF_ERROR(BackingWrite(fd, command.data(), command.size()).status())
      << " to kprobe_events: " << command;
  return absl::OkStatus();
}

std::string ErrorLog() {
  auto log = ReadFileToString(absl::StrCat(kTracing, "/error_log"));
  return log.ok() ? *log : std::string("(no error_log)");
}

// Dynamic probes for btrfs on Linux v6.18: btrfs_sync_log_enter is missing and
// btrfs_transaction_commit prints no state (include/trace/events/btrfs.h:183,
// btrfs_transaction_commit).
// - btrfs_sync_log (fs/btrfs/tree-log.c:3313) fires once per log-tree sync;
//   its only caller is btrfs_sync_file (fs/btrfs/file.c:1770).
// - btrfs_commit_transaction (fs/btrfs/transaction.c:2180) return probe:
//   returns 0 at TRANS_STATE_COMPLETED (fs/btrfs/transaction.c:2571,
//   btrfs_commit_transaction) and to a joiner of a commit in flight, which
//   fires no btrfs_transaction_commit, so sync_point_counts.cc:CheckBtrfs
//   fails the run on the mismatch; aborts return an error via
//   cleanup_transaction (fs/btrfs/transaction.c:2611,
//   btrfs_commit_transaction).
// Probe syntax: Documentation/trace/kprobetrace.rst:27. Returns probe names.
absl::StatusOr<std::vector<std::string>> RegisterBtrfsProbes() {
  std::vector<std::string> probes;
  auto register_probe = [&](std::string_view name,
                            std::string_view command) -> absl::Status {
    // An earlier crashed run of this benchmark may have left the probe
    // registered; removing a missing one only fails with ENOENT.
    (void)AppendProbe(absl::StrCat("-:", kProbeGroup, "/", name, "\n"));
    RETURN_IF_ERROR(AppendProbe(absl::StrCat(command, "\n")))
        << " error_log: " << ErrorLog();
    probes.emplace_back(name);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(register_probe(
      kBtrfsLogProbe,
      absl::StrCat("p:", kProbeGroup, "/", kBtrfsLogProbe, " btrfs_sync_log")));
  RETURN_IF_ERROR(register_probe(
      kBtrfsCommitProbe, absl::StrCat("r:", kProbeGroup, "/", kBtrfsCommitProbe,
                                      " btrfs_commit_transaction "
                                      "ret=$retval:s32")));
  return probes;
}

constexpr size_t kProfileFields = 3;
constexpr size_t kProfileMissedIndex = 2;

absl::Status CheckSingleProbe(std::string_view profile,
                              std::string_view probe) {
  for (std::string_view line : absl::StrSplit(profile, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    if (fields.empty() || fields[0] != probe) continue;
    uint64_t missed = 0;
    if (fields.size() != kProfileFields ||
        !absl::SimpleAtoi(fields[kProfileMissedIndex], &missed)) {
      return InvalidArgumentErrorBuilder() << "kprobe_profile: " << profile;
    }
    if (missed != 0) {
      return FailedPreconditionErrorBuilder()
             << "kprobe " << probe << " missed " << missed << " hits";
    }
    return absl::OkStatus();
  }
  return InvalidArgumentErrorBuilder()
         << "kprobe_profile lacks " << probe << ": " << profile;
}

// Documentation/trace/kprobetrace.rst:177,
// "/sys/kernel/tracing/kprobe_profile": per probe its name, its hits and its
// missed hits. A missed hit is a sync point call no count saw, so the run fails
// instead of reporting a low count.
absl::Status CheckProbeMisses(const std::vector<std::string> &probes) {
  if (probes.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(auto profile,
                   ReadFileToString(absl::StrCat(kTracing, "/kprobe_profile")));
  for (const auto &probe : probes) {
    RETURN_IF_ERROR(CheckSingleProbe(profile, probe));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<std::string>> SetUpTrace(const Tracefs &tracefs,
                                                    SyncFilesystem filesystem,
                                                    unsigned device_major,
                                                    unsigned device_minor) {
  std::vector<std::string> probes;
  RETURN_IF_ERROR(NewInstance(kInstance));
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
  RETURN_IF_ERROR(Write(tracefs.Path("trace_clock"), "counter"));
  RETURN_IF_ERROR(Write(tracefs.Path("options/overwrite"), "0"));
  RETURN_IF_ERROR(
      Write(tracefs.Path("buffer_size_kb"), absl::StrCat(kTraceKb)));
  std::vector<std::string_view> events = {
      "block/block_bio_queue", "writeback/writeback_single_inode",
      "writeback/writeback_start", "workqueue/workqueue_execute_start"};
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      events.insert(events.end(),
                    {"jbd2/jbd2_start_commit", "jbd2/jbd2_update_log_tail"});
      break;
    case SyncFilesystem::kXfs:
      events.insert(events.end(),
                    {"xfs/xfs_log_force", "xfs/xlog_iclog_write",
                     "xfs/xfs_blockgc_worker", "xfs/xfs_inodegc_worker"});
      break;
    case SyncFilesystem::kBtrfs:
      // btrfs_transaction_commit stays enabled: it must agree with the commit
      // probe (sync_point_counts.cc:CheckBtrfs).
      events.insert(events.end(), {"btrfs/btrfs_transaction_commit",
                                   "btrfs/btrfs_work_sched"});
      ASSIGN_OR_RETURN(probes, RegisterBtrfsProbes());
      break;
  }
  // tracefs dev_t encoding: note S4.2, MKDEV(major, minor).
  RETURN_IF_ERROR(
      Write(tracefs.Path("events/block/block_bio_queue/filter"),
            absl::StrCat("dev == ", (device_major << 20) | device_minor)));
  for (auto event : events) {
    RETURN_IF_ERROR(
        Write(tracefs.Path(absl::StrCat("events/", event, "/enable")), "1"));
  }
  for (const auto &probe : probes) {
    // A grouped kprobe's event lives under its group, not kprobes: the group
    // is the event's class system (kernel/trace/trace_probe.c:2088,
    // trace_probe_init, Linux v6.18); events/kprobes/ holds only ungrouped
    // probes (test/qemu/guest/flight_probe_test.cc:TraceOneRename).
    RETURN_IF_ERROR(Write(tracefs.Path(absl::StrCat("events/", kProbeGroup, "/",
                                                    probe, "/enable")),
                          "1"));
  }
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "1"));
  return probes;
}

absl::Status CheckLoss(const Tracefs &tracefs) {
  ASSIGN_OR_RETURN(auto cpus, ListFlightCpus(tracefs));
  if (cpus.size() != 1) {
    return FailedPreconditionErrorBuilder() << "need one vCPU";
  }
  for (int cpu : cpus) {
    ASSIGN_OR_RETURN(auto text, ReadFileToString(tracefs.Path(absl::StrCat(
                                    "per_cpu/cpu", cpu, "/stats"))));
    ASSIGN_OR_RETURN(auto stats, ParseFlightCpuStats(text));
    if (stats.overrun != 0 || stats.commit_overrun != 0 || stats.dropped != 0) {
      return FailedPreconditionErrorBuilder()
             << "tracefs loss cpu" << cpu << ": " << text;
    }
  }
  return absl::OkStatus();
}

// The state after the kernel's writeback and the filesystem's own commit,
// reached by events and never by a wait for time. The flushers are woken by a
// write of a new value to vm.dirty_writeback_centisecs
// (mm/page-writeback.c:dirty_writeback_centisecs_handler); the filesystem
// commits by its own timer (ext4 and btrfs `commit=1`, xfs's log worker under
// xfssyncd_centisecs=100). Passes (wake, commit, wake) repeat until one
// queues no bio since the end of the one before: the SYNC_COST2 line's proof.
// syncfs is not used, since it forces what the kernel's timers would leave.
// tracefs dev_t encoding, MKDEV(major, minor), as SetUpTrace writes it.
constexpr unsigned kMinorBits = 20;
constexpr std::string_view kSettleInstance = "sync_point_settle";
constexpr std::string_view kWritebackSysctl =
    "/proc/sys/vm/dirty_writeback_centisecs";
// An hour, in centiseconds: the flusher's period in the whole guest. Not 0,
// with which the first dirty inode of a bdi wakes the flusher at once
// (TheFirstFileOfAMountWakesNoFlusher).
constexpr std::array<std::string_view, 2> kWakePeriods = {"360000", "360001"};
// A bound on passes, a count and not a time: a filesystem that keeps writing
// after twelve passes is not settling.
constexpr int kMaxSettlePasses = 12;
constexpr size_t kPipeReadBytes = 65536;

struct Settled {
  int passes = 0;
  uint64_t bios = 0;
  uint64_t requests_issued = 0;
  uint64_t requests_completed = 0;
  uint64_t dirty_kb = 0;
  uint64_t writeback_kb = 0;
  uint64_t journal_tid = 0;
  uint64_t journal_committed_tid = 0;
  uint64_t btrfs_generation = 0;
  uint64_t worker_runs = 0;
};

class Settle {
 public:
  // `verbose` prints each bio and worker event the settle reads, for a case
  // small enough to read.
  Settle(SyncFilesystem filesystem, unsigned major, unsigned minor,
         const FileDescriptor &root, bool verbose)
      : filesystem_(filesystem),
        major_(major),
        minor_(minor),
        root_(&root),
        show_events_(verbose) {}
  Settle(const Settle &) = delete;
  Settle &operator=(const Settle &) = delete;
  Settle(Settle &&) = delete;
  Settle &operator=(Settle &&) = delete;
  ~Settle() {
    pipe_ = FileDescriptor();
    RemoveInstance(kSettleInstance);
  }

  // Starts recording; call before the change, so no commit or handle is
  // missed.
  absl::Status Start() {
    if (filesystem_ == SyncFilesystem::kXfs) RETURN_IF_ERROR(EmptyAil());
    RETURN_IF_ERROR(NewInstance(kSettleInstance));
    Tracefs tracefs(kSettleInstance);
    RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
    RETURN_IF_ERROR(Write(tracefs.Path("trace_clock"), "counter"));
    RETURN_IF_ERROR(Write(tracefs.Path("options/overwrite"), "0"));
    RETURN_IF_ERROR(
        Write(tracefs.Path("buffer_size_kb"), absl::StrCat(kTraceKb)));
    std::string device = absl::StrCat((major_ << kMinorBits) | minor_);
    for (std::string_view event :
         {"block/block_bio_queue", "block/block_rq_issue",
          "block/block_rq_complete"}) {
      RETURN_IF_ERROR(
          Write(tracefs.Path(absl::StrCat("events/", event, "/filter")),
                absl::StrCat("dev == ", device)));
      RETURN_IF_ERROR(
          Write(tracefs.Path(absl::StrCat("events/", event, "/enable")), "1"));
    }
    // The end of each flusher pass: what a wake waits for, with a page dirty.
    std::vector<std::string_view> others = {"workqueue/workqueue_queue_work",
                                            "workqueue/workqueue_execute_start",
                                            "workqueue/workqueue_execute_end"};
    if (filesystem_ == SyncFilesystem::kExt4) {
      others.insert(others.end(),
                    {"jbd2/jbd2_handle_start", "jbd2/jbd2_end_commit"});
    } else if (filesystem_ == SyncFilesystem::kXfs) {
      others.insert(others.end(), {"xfs/xfs_ail_insert", "xfs/xfs_ail_move",
                                   "xfs/xfs_ail_delete"});
    }
    for (std::string_view event : others) {
      RETURN_IF_ERROR(
          Write(tracefs.Path(absl::StrCat("events/", event, "/enable")), "1"));
    }
    RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "1"));
    ASSIGN_OR_RETURN(
        pipe_,
        BackingOpenat(DirFd::kCwd, tracefs.Path("trace_pipe"), O_RDONLY));
    return absl::OkStatus();
  }

  // Runs passes until one is idle, then puts the filesystem's own timers back
  // to what the window runs under. `Settled` is the proof.
  absl::StatusOr<Settled> Run() {
    int pass = 0;
    // A pass is idle when no bio was queued since the end of the pass before:
    // the writes a worker's last run set going count against the pass that
    // follows it.
    uint64_t quiet_since = bios_;
    for (; pass < kMaxSettlePasses; ++pass) {
      // btrfs keeps its dirty metadata pages (the btree inode's) until the
      // commit writes them, so there the commit comes first.
      if (filesystem_ != SyncFilesystem::kBtrfs) {
        Step("wake", pass);
        RETURN_IF_ERROR(WakeAndWait());
        RETURN_IF_ERROR(DrainUntilClean());
      }
      Step("commit", pass);
      RETURN_IF_ERROR(WaitForCommit());
      // What the commit left dirty (ext4's journalled buffers, ready to be
      // checkpointed) is the next flusher pass's.
      Step("wake-after-commit", pass);
      RETURN_IF_ERROR(WakeAndWait());
      RETURN_IF_ERROR(DrainUntilClean());
      ASSIGN_OR_RETURN(bool dirty_free, IsDirtyFree());
      Step("done", pass);
      ASSIGN_OR_RETURN(bool committed, Committed());
      if (bios_ == quiet_since && committed && dirty_free) break;
      quiet_since = bios_;
    }
    if (pass == kMaxSettlePasses) {
      return FailedPreconditionErrorBuilder()
             << "the filesystem still wrote after " << kMaxSettlePasses
             << " passes (bios " << bios_ << ")";
    }
    Step("timers-back", pass);
    RETURN_IF_ERROR(PutTimersBack());
    return FinalPasses(pass);
  }

  // Waits for the disk's events until no page is dirty or under writeback and
  // no request is in flight (an xfs log or metadata write is no page), and
  // until xfs's AIL is empty: the end of the log worker is not the end of the
  // push it started, whose thread may not have run yet. The worker pushes
  // again at each period until the AIL is empty. After its last short period
  // (PutTimersBack) nothing new is in the log, since the pass before was idle,
  // so that run pushes all there is. An
  // event ends each wait, never a timeout: a request in flight completes, and
  // its completion is an event (checked again after a read, as the count
  // drops just after the event it follows).
  absl::Status DrainUntilClean() {
    while (true) {
      RETURN_IF_ERROR(Pump(false));
      ASSIGN_OR_RETURN(bool clean, IsClean());
      if (clean) {
        // An end_bbio_data_write between the first read and Writeback's queues
        // its work and ends the writeback: read the trace again, so that the
        // work is seen before Empty() is asked. Not when pages are under
        // writeback: the events that end it must be left to wake the wait.
        RETURN_IF_ERROR(Pump(false));
        if (btrfs_work_.Empty() && ail_.Count() == 0) {
          ASSIGN_OR_RETURN(bool idle, NothingInFlight());
          if (idle) return absl::OkStatus();
        }
      }
      Step("waiting", -1);
      RETURN_IF_ERROR(Pump(true));
    }
  }

  // The items the last read of the trace left in xfs's AIL.
  size_t ItemsInAil() const { return ail_.Count(); }

 private:
  // Writes what the baseline left in the AIL, so that the trace that begins
  // now sees each item of it: a freeze waits until the AIL is empty and covers
  // the log (fs/xfs/xfs_log.c:xfs_log_quiesce, Linux v6.12), and the thaw
  // starts the log worker again.
  absl::Status EmptyAil() {
    RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(*root_, 0).status());
    return BackingIoctl<FITHAW>(*root_, 0).status();
  }

  // The timers are as the window runs under them: kernel writeback passes
  // alone from here, two idle ones in a row (a flusher pass leaves an inode
  // dirtied in the jiffy of the wake to the next pass).
  absl::StatusOr<Settled> FinalPasses(int pass) {
    int idle_passes = 0;
    uint64_t quiet_since = bios_;
    for (int extra = 0; idle_passes < 2; ++extra) {
      if (extra == kMaxSettlePasses) {
        return FailedPreconditionErrorBuilder()
               << "the filesystem still wrote after the timers were put back";
      }
      Step("final-wake", extra);
      RETURN_IF_ERROR(WakeAndWait());
      RETURN_IF_ERROR(DrainUntilClean());
      ASSIGN_OR_RETURN(bool dirty_free, IsDirtyFree());
      ASSIGN_OR_RETURN(bool committed, Committed());
      if (!committed) {
        return FailedPreconditionErrorBuilder()
               << "a transaction is running after the timers were put back";
      }
      if (bios_ == quiet_since && dirty_free) {
        ++idle_passes;
      } else {
        idle_passes = 0;
        quiet_since = bios_;
      }
    }
    return Proof(pass + 1);
  }

  // Where a settle is, on the serial console: what is waiting when a guest
  // stops.
  void Step(std::string_view what, int pass) const {
    if (!show_events_) return;
    absl::PrintF(
        "SETTLE %s pass=%d bios=%u dirty_kb=%u writeback_kb=%u "
        "handle_tid=%u commit_tid=%u worker_runs=%u\n",
        what, pass, bios_, dirty_kb_, writeback_kb_, handle_tid_, commit_tid_,
        worker_runs_);
  }

  // A write of a value the sysctl does not have wakes the flushers: the one of
  // the two that it has not now.
  static absl::Status WakeFlusher() {
    ASSIGN_OR_RETURN(std::string now, ReadFileToString(kWritebackSysctl));
    bool first = absl::StripAsciiWhitespace(now) == kWakePeriods[0];
    return Write(kWritebackSysctl, kWakePeriods[first ? 1 : 0]);
  }

  bool OnDevice(std::string_view payload) const {
    return payload.starts_with(absl::StrCat("dev ", major_, ",", minor_, " "));
  }

  // The flusher work's life: queued, running, ended.
  void FlusherEvent(std::string_view name) {
    if (name == "workqueue_queue_work") {
      flusher_queued_ = true;
    } else if (name == "workqueue_execute_start") {
      flusher_queued_ = false;
      flusher_running_ = true;
    } else if (name == "workqueue_execute_end") {
      flusher_running_ = false;
    }
  }

  absl::Status Consume(std::string_view line) {
    ASSIGN_OR_RETURN(TraceLine event, ParseTraceLine(line));
    if (filesystem_ == SyncFilesystem::kBtrfs) btrfs_work_.Consume(event);
    if (filesystem_ == SyncFilesystem::kXfs) ail_.Consume(event);
    if (show_events_ && event.name != "block_rq_issue" &&
        event.name != "block_rq_complete") {
      absl::PrintF("SETTLE-EVENT %s\n", line);
    }
    if (event.name == "block_bio_queue") {
      ++bios_;
    } else if (event.name == "block_rq_issue") {
      ++issued_;
    } else if (event.name == "block_rq_complete") {
      ++completed_;
    } else if (absl::StrContains(event.payload, "wb_workfn")) {
      FlusherEvent(event.name);
    } else if (event.name == "jbd2_handle_start" && OnDevice(event.payload)) {
      ASSIGN_OR_RETURN(uint64_t tid, TraceNumber(event.payload, "tid"));
      handle_tid_ = std::max(handle_tid_, tid);
    } else if (event.name == "jbd2_end_commit" && OnDevice(event.payload)) {
      ASSIGN_OR_RETURN(uint64_t tid, TraceNumber(event.payload, "transaction"));
      commit_tid_ = std::max(commit_tid_, tid);
    } else if (event.name == "workqueue_execute_end" &&
               absl::StrContains(event.payload, "xfs_log_worker")) {
      ++worker_runs_;
    }
    return absl::OkStatus();
  }

  // Reads what the pipe has; with `block`, waits for at least one read first.
  // poll(2) of the pipe is the wait: it returns when an event is there.
  absl::Status Pump(bool block) {
    bool waited = !block;
    while (true) {
      ASSIGN_OR_RETURN(short revents,
                       syscalls::poll(pipe_, POLLIN, waited ? 0 : -1));
      if (revents == 0) return absl::OkStatus();
      waited = true;
      std::string buffer(kPipeReadBytes, '\0');
      ASSIGN_OR_RETURN(size_t n,
                       BackingRead(pipe_, buffer.data(), buffer.size()));
      if (n == 0) return InternalErrorBuilder() << "trace_pipe ended";
      pending_.append(buffer, 0, n);
      size_t end = 0;
      while ((end = pending_.find('\n')) != std::string::npos) {
        std::string_view line(pending_.data(), end);
        if (!line.empty() && !line.starts_with("#")) {
          RETURN_IF_ERROR(Consume(line));
        }
        pending_.erase(0, end + 1);
      }
    }
  }

  static absl::StatusOr<uint64_t> Meminfo(std::string_view key) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString("/proc/meminfo"));
    return TraceNumber(text, key);
  }

  // Wakes the flushers and waits for the pass the wake queued. The write
  // runs wakeup_flusher_threads in this task's own context: wb_start_writeback
  // returns at once if the disk has no dirty inode, else wb_wakeup queues
  // wb_workfn with no delay (mod_delayed_work; fs/fs-writeback.c, Linux
  // v7.3-rc7), so when the write returns the trace holds the queue_work of
  // wb_workfn or the disk had nothing for the flusher (an idle pass by
  // definition: the journalled ext4 buffers that wait for a checkpoint are
  // that case). A wb_workfn already queued or running is awaited too. The
  // events carry no disk, so another disk's flusher would be waited for
  // as well, which is harmless: the guest has one.
  absl::Status WakeAndWait() {
    RETURN_IF_ERROR(WakeFlusher());
    RETURN_IF_ERROR(Pump(false));
    while (flusher_queued_ || flusher_running_) RETURN_IF_ERROR(Pump(true));
    return absl::OkStatus();
  }

  // The dirty pages left when a pass writes nothing more are reported
  // (SYNC_COST2 dirty_kb), not waited for: ext4 keeps the journalled metadata
  // buffers that await a checkpoint dirty, and the flusher does not write
  // them (measured: 20 kB after 12 passes at N = 10,000), and btrfs keeps
  // 32 kB. Whether the filesystem has more to write is what the bios say.
  absl::StatusOr<bool> IsDirtyFree() {
    ASSIGN_OR_RETURN(dirty_kb_, Meminfo("Dirty:"));
    return true;
  }

  // No page dirty or under writeback, from the kernel's own count. (The
  // requests the tracepoints saw are not compared: an empty flush completes
  // two requests for the one it issues, so issued and completed differ.)
  absl::StatusOr<bool> IsClean() {
    ASSIGN_OR_RETURN(dirty_kb_, Meminfo("Dirty:"));
    ASSIGN_OR_RETURN(writeback_kb_, Meminfo("Writeback:"));
    // Dirty pages are not waited for: nothing may be coming (btrfs keeps 32 kB
    // of dirty metadata after a commit with no transaction running; a flusher
    // pass leaves what was dirtied in its jiffy). Each pass wakes the flusher
    // again, and an idle pass needs no dirty page (IsDirtyFree).
    return writeback_kb_ == 0;
  }

  static absl::StatusOr<bool> NothingInFlight() {
    ASSIGN_OR_RETURN(std::string inflight,
                     ReadFileToString("/sys/block/vdb/inflight"));
    std::vector<std::string_view> counts =
        absl::StrSplit(inflight, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    return counts.size() == 2 && counts[0] == "0" && counts[1] == "0";
  }

  absl::StatusOr<uint64_t> BtrfsGeneration() {
    btrfs_ioctl_fs_info_args args = {};
    args.flags = BTRFS_FS_INFO_FLAG_GENERATION;
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_FS_INFO>(*root_, &args).status());
    return args.generation;
  }

  // No transaction runs: ext4 has no handle newer than the newest commit;
  // btrfs's generation, read now, is the one last waited for.
  absl::StatusOr<bool> Committed() {
    switch (filesystem_) {
      case SyncFilesystem::kExt4:
        RETURN_IF_ERROR(Pump(false));
        return handle_tid_ <= commit_tid_;
      case SyncFilesystem::kBtrfs: {
        ASSIGN_OR_RETURN(btrfs_generation_, BtrfsGeneration());
        return committed_generation_ == btrfs_generation_;
      }
      case SyncFilesystem::kXfs:
        return true;
    }
    return false;
  }

  // Waits for the filesystem's own commit of what it has running.
  absl::Status WaitForCommit() {
    switch (filesystem_) {
      case SyncFilesystem::kExt4:
        // A handle newer than the newest commit is in a running transaction,
        // which j_commit_timer commits (commit=1): fs/jbd2/transaction.c:
        // jbd2_get_transaction arms it, jbd2_end_commit follows the commit.
        RETURN_IF_ERROR(Pump(false));
        while (handle_tid_ > commit_tid_) RETURN_IF_ERROR(Pump(true));
        return absl::OkStatus();
      case SyncFilesystem::kBtrfs:
        // fs_info->generation is the running transaction's id while one runs;
        // BTRFS_IOC_WAIT_SYNC of it returns when the commit thread has
        // committed it, and at once if none runs
        // (kernel_facts_btrfs_commit_test.cc).
        while (true) {
          ASSIGN_OR_RETURN(uint64_t generation, BtrfsGeneration());
          RETURN_IF_ERROR(
              BackingIoctl<BTRFS_IOC_WAIT_SYNC>(*root_, &generation).status());
          ASSIGN_OR_RETURN(btrfs_generation_, BtrfsGeneration());
          committed_generation_ = generation;
          if (btrfs_generation_ == generation) return absl::OkStatus();
        }
      case SyncFilesystem::kXfs: {
        // One more end of the log worker: it forces the log, pushes the AIL
        // and covers an idle log (fs/xfs/xfs_log.c:xfs_log_worker).
        RETURN_IF_ERROR(Pump(false));
        uint64_t target = worker_runs_ + 1;
        while (worker_runs_ < target) RETURN_IF_ERROR(Pump(true));
        return absl::OkStatus();
      }
    }
    return absl::OkStatus();
  }

  // What the window runs under: no timer commit in it.
  // Only xfs's worker period is changed: ext4 and btrfs keep the commit
  // interval of their mount, commit=1 in a written-back cell (a remount calls
  // sync_filesystem, fs/btrfs/super.c:btrfs_reconfigure, a syncfs inside the
  // settle). With a transaction committed and no bio owed their timer finds
  // nothing to commit, and a commit in the window would be counted as the sync
  // point's (CheckShapeCounts says how it shows). xfs's sysctl goes to the long
  // period after the target run is taken, so that the run's end, which re-arms
  // with the new period, is the one awaited and cannot be eaten before.
  absl::Status PutTimersBack() {
    if (filesystem_ != SyncFilesystem::kXfs) return absl::OkStatus();
    RETURN_IF_ERROR(Pump(false));
    uint64_t target = worker_runs_ + 1;
    RETURN_IF_ERROR(Write(kXfsWorkerSysctl, kXfsWorkerLong));
    while (worker_runs_ < target) RETURN_IF_ERROR(Pump(true));
    return absl::OkStatus();
  }

  absl::StatusOr<Settled> Proof(int passes) {
    RETURN_IF_ERROR(Pump(false));
    ASSIGN_OR_RETURN(bool clean, IsClean());
    ASSIGN_OR_RETURN(bool idle, NothingInFlight());
    ASSIGN_OR_RETURN(bool committed, Committed());
    RETURN_IF_ERROR(Pump(false));
    if (!clean || !idle || !committed || !btrfs_work_.Empty() ||
        ail_.Count() != 0) {
      return FailedPreconditionErrorBuilder()
             << "not settled: dirty " << dirty_kb_ << " kB, writeback "
             << writeback_kb_ << " kB, idle " << idle << ", btrfs work "
             << (btrfs_work_.Empty() ? "none" : "queued")
             << ", items in the AIL " << ail_.Count();
    }
    return Settled{.passes = passes,
                   .bios = bios_,
                   .requests_issued = issued_,
                   .requests_completed = completed_,
                   .dirty_kb = dirty_kb_,
                   .writeback_kb = writeback_kb_,
                   .journal_tid = handle_tid_,
                   .journal_committed_tid = commit_tid_,
                   .btrfs_generation = btrfs_generation_,
                   .worker_runs = worker_runs_};
  }

  SyncFilesystem filesystem_;
  unsigned major_;
  unsigned minor_;
  const FileDescriptor *absl_nonnull root_;
  bool show_events_;
  FileDescriptor pipe_;
  std::string pending_;
  QueuedWork btrfs_work_;
  AilItems ail_;
  bool flusher_queued_ = false;
  bool flusher_running_ = false;
  uint64_t bios_ = 0;
  uint64_t issued_ = 0;
  uint64_t completed_ = 0;
  uint64_t handle_tid_ = 0;
  uint64_t commit_tid_ = 0;
  uint64_t worker_runs_ = 0;
  uint64_t btrfs_generation_ = 0;
  uint64_t committed_generation_ = 0;
  uint64_t dirty_kb_ = 0;
  uint64_t writeback_kb_ = 0;
};

struct Result {
  SyncCounts counts;
  Settled settled;
  // The inodes the kernel holds before and after a drop (0 without one).
  uint64_t inodes_before = 0;
  uint64_t inodes_after = 0;
  absl::Duration wall;
  bool root_fsync;
};

absl::Status FsyncFiles(const SyncCase &spec, const Workload &work,
                        bool with_directory = true) {
  for (const Handle &handle : work.files) {
    RETURN_IF_ERROR(FsyncByHandle(work.root, handle));
  }
  if (with_directory && spec.shape == SyncShape::kNewFiles) {
    RETURN_IF_ERROR(FsyncByHandle(work.root, work.files_directory_handle));
  }
  return absl::OkStatus();
}

// The btrfs commit as the sync point makes it.
absl::Status CommitPair(
    const FileDescriptor &root) {  // BTRFS_IOC_START_SYNC attaches the running
                                   // transaction and commits it
  // asynchronously (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync;
  // fs/btrfs/transaction.c:1968, btrfs_commit_transaction_async, Linux
  // v6.18); BTRFS_IOC_WAIT_SYNC waits for that transid
  // (fs/btrfs/ioctl.c:3121, btrfs_ioctl_wait_sync;
  // fs/btrfs/transaction.c:995, btrfs_wait_for_commit). With no running
  // transaction START_SYNC returns the last committed transid, WAIT_SYNC
  // returns immediately, and the zero-commit window fails closed in
  // sync_point_counts.cc:CheckBtrfs.
  uint64_t transid = 0;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_START_SYNC>(root, &transid).status())
      << "while starting btrfs sync";
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_WAIT_SYNC>(root, &transid).status())
      << "while waiting for btrfs transid " << transid;
  return absl::OkStatus();
}

// When the sync point's own calls ended: a form that waits for its last
// commit for the window's sake (LastStart) stops the clock before that wait,
// which the product does not make.
struct ArmClock {
  bool stopped = false;
  absl::Duration at;
};

// The last START_SYNC of a btrfs form. The window stays open until that
// commit has ended (WAIT_SYNC of its transid), so that what it writes is
// counted beside the rest and leaks into no later cell; the marker comes
// before the call, since the commit thread may queue its bios before the
// caller could write one after it.
absl::Status LastStart(const FileDescriptor &root, const Tracefs &tracefs,
                       ArmClock &clock) {
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_last_start"));
  uint64_t transid = 0;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_START_SYNC>(root, &transid).status())
      << "while starting the last btrfs sync";
  ASSIGN_OR_RETURN(auto now, syscalls::clock_gettime(CLOCK_MONOTONIC));
  clock = {.stopped = true, .at = absl::DurationFromTimespec(now)};
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_WAIT_SYNC>(root, &transid).status())
      << "while waiting for the last btrfs transid " << transid;
  return absl::OkStatus();
}

// The inodes the kernel holds: the first number of /proc/sys/fs/inode-nr
// (fs/inode.c, get_nr_inodes). A drop frees the clean unused ones, so the
// count falls: the proof that inodes were dropped (ext4 then reads nothing:
// the inode-table buffers of a committed transaction stay pinned).
absl::StatusOr<uint64_t> CachedInodes() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString("/proc/sys/fs/inode-nr"));
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
  uint64_t count = 0;
  if (words.empty() || !absl::SimpleAtoi(words[0], &count)) {
    return InvalidArgumentErrorBuilder() << "inode-nr: " << text;
  }
  return count;
}

absl::Status RangeFiles(const SyncCase &spec, const Workload &work) {
  if (spec.shape != SyncShape::kNewFiles) return absl::OkStatus();
  for (const Handle &handle : work.files) {
    ASSIGN_OR_RETURN(auto fd,
                     BackingOpenByHandleAt(work.root, handle.Raw(), O_RDONLY));
    RETURN_IF_ERROR(BackingWriteOut(fd));
  }
  return absl::OkStatus();
}

// The btrfs forms of step 2 (see SyncArm).
absl::Status RunBtrfsForm(const SyncCase &spec, const Workload &work,
                          const Tracefs &tracefs, ArmClock &clock) {
  bool ranges = spec.arm == SyncArm::kRangeCommitFsyncCommit;
  if (ranges) {
    RETURN_IF_ERROR(RangeFiles(spec, work));
  } else {
    RETURN_IF_ERROR(FsyncFiles(spec, work, false));
  }
  RETURN_IF_ERROR(CommitPair(work.root));
  if (ranges) RETURN_IF_ERROR(FsyncFiles(spec, work, false));
  return LastStart(work.root, tracefs, clock);
}

// dcfs/backing.cc:SyncBacking and SyncfsMadeDurable, without cache work.
absl::Status RunSyncfs(const Workload &work, bool root_fsync) {
  RETURN_IF_ERROR(BackingSyncfs(work.root));
  ASSIGN_OR_RETURN(auto vfs, BackingFstatvfs(work.root));
  if ((vfs.f_flag & ST_RDONLY) != 0) {
    return FailedPreconditionErrorBuilder() << "backing went read-only";
  }
  if (root_fsync) RETURN_IF_ERROR(BackingFsync(work.root));
  return absl::OkStatus();
}

// One fsync per changed object: the files and their directory, or the
// directories, the first of which is marked.
absl::Status RunFsyncs(const SyncCase &spec, const Workload &work,
                       const Tracefs &tracefs) {
  if (spec.shape != SyncShape::kDirectories) return FsyncFiles(spec, work);
  for (size_t i = 0; i < work.directories.size(); ++i) {
    RETURN_IF_ERROR(BackingFsync(work.directories[i]));
    if (i == 0) {
      RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "first_done"));
    }
  }
  return absl::OkStatus();
}

// The sync point's calls of one arm.
absl::Status RunArm(const SyncCase &spec, const Workload &work,
                    const Tracefs &tracefs, bool root_fsync, ArmClock &clock) {
  switch (spec.arm) {
    case SyncArm::kSyncfs:
      return RunSyncfs(work, root_fsync);
    case SyncArm::kCommit:
      RETURN_IF_ERROR(CommitPair(work.root));
      // The original directory cell stops there; a file shape's is the chmod
      // form of the design: START_SYNC, WAIT_SYNC, START_SYNC.
      if (spec.shape == SyncShape::kDirectories) return absl::OkStatus();
      return LastStart(work.root, tracefs, clock);
    case SyncArm::kRangeThenRoot:
      // Step 2 on ext4: the written files' pages are written and waited for,
      // then the root is fsynced, which commits the running transaction
      // (fs/ext4/fsync.c:ext4_fsync_journal).
      RETURN_IF_ERROR(RangeFiles(spec, work));
      return BackingFsync(work.root);
    case SyncArm::kFsyncThenCommit:
    case SyncArm::kRangeCommitFsyncCommit:
      return RunBtrfsForm(spec, work, tracefs, clock);
    case SyncArm::kFsync:
      return RunFsyncs(spec, work, tracefs);
  }
  return absl::OkStatus();
}

absl::StatusOr<Result> Measure(const SyncCase &spec) {
  RETURN_IF_ERROR(RaiseDescriptorLimit(spec.directories));
  bool written_back = spec.state == SyncState::kWrittenBack;
  RETURN_IF_ERROR(Format(spec.filesystem));
  RETURN_IF_ERROR(Mount(spec.filesystem, written_back ? kShortCommitSeconds
                                                      : kLongCommitSeconds));
  absl::Cleanup unmount = [] { BackingUmount2(kMount, 0).IgnoreError(); };
  ASSIGN_OR_RETURN(auto work, Baseline(spec));
  ASSIGN_OR_RETURN(auto dev_stat, syscalls::stat(kDevice));
  unsigned disk_major = major(dev_stat.st_rdev);
  unsigned disk_minor = minor(dev_stat.st_rdev);
  ASSIGN_OR_RETURN(std::string bdi,
                   BdiName(spec.filesystem, disk_major, disk_minor));
  ASSIGN_OR_RETURN(auto fs, BackingFstatfs(work.root));
  ASSIGN_OR_RETURN(auto kernel, syscalls::uname());
  bool root_fsync =
      !BackingFilesystemFor(static_cast<int64_t>(fs.f_type), kernel.release)
           .syncfs_fails_when_stopped;
  Tracefs tracefs(kInstance);
  std::vector<std::string> probes;
  // The instance goes first: while an instance's enabled event holds a probe,
  // removing it fails
  // (test/qemu/guest/flight_probe_test.cc:KprobeOnVfsRenameNamesBothEntries).
  absl::Cleanup tracing = [&] {
    RemoveInstance(kInstance);
    for (const auto &probe : probes) {
      (void)AppendProbe(absl::StrCat("-:", kProbeGroup, "/", probe, "\n"));
    }
  };
  Settled settled;
  uint64_t inodes_before = 0;
  uint64_t inodes_after = 0;
  if (written_back) {
    // The measurement's own trace starts only after the state is proved.
    Settle settle(spec.filesystem, disk_major, disk_minor, work.root,
                  Count(spec) <= 1);
    RETURN_IF_ERROR(settle.Start());
    RETURN_IF_ERROR(Dirty(spec, work));
    ASSIGN_OR_RETURN(settled, settle.Run());
    if (spec.drop_inodes) {
      ASSIGN_OR_RETURN(inodes_before, CachedInodes());
      RETURN_IF_ERROR(Write("/proc/sys/vm/drop_caches", "3"));
      ASSIGN_OR_RETURN(inodes_after, CachedInodes());
      RETURN_IF_ERROR(CheckDropFell(inodes_before, inodes_after, spec.files));
    }
  }
  ASSIGN_OR_RETURN(
      probes, SetUpTrace(tracefs, spec.filesystem, disk_major, disk_minor));
  if (!written_back) RETURN_IF_ERROR(Dirty(spec, work));
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_begin"));
  ASSIGN_OR_RETURN(auto start, syscalls::clock_gettime(CLOCK_MONOTONIC));
  ArmClock clock;
  RETURN_IF_ERROR(RunArm(spec, work, tracefs, root_fsync, clock));
  ASSIGN_OR_RETURN(auto end, syscalls::clock_gettime(CLOCK_MONOTONIC));
  auto wall = (clock.stopped ? clock.at : absl::DurationFromTimespec(end)) -
              absl::DurationFromTimespec(start);
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_end"));
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
  RETURN_IF_ERROR(CheckLoss(tracefs));
  RETURN_IF_ERROR(CheckProbeMisses(probes));
  ASSIGN_OR_RETURN(auto trace, ReadFileToString(tracefs.Path("trace")));
  ASSIGN_OR_RETURN(auto counts, ParseSyncTrace(trace, spec, bdi));
  return Result{.counts = counts,
                .settled = settled,
                .inodes_before = inodes_before,
                .inodes_after = inodes_after,
                .wall = wall,
                .root_fsync = spec.arm == SyncArm::kSyncfs && root_fsync};
}

std::string_view ArmName(SyncArm arm) {
  switch (arm) {
    case SyncArm::kFsync:
      return "A";
    case SyncArm::kSyncfs:
      return "B";
    case SyncArm::kCommit:
      return "C";
    case SyncArm::kRangeThenRoot:
      return "D";
    case SyncArm::kFsyncThenCommit:
      return "F";
    case SyncArm::kRangeCommitFsyncCommit:
      return "J";
  }
  return "unknown";
}

void Report(const SyncCase &spec, int run, const Result &result) {
  const auto &c = result.counts;
  absl::PrintF(
      "SYNC_COST fs=%s N=%d case=%s arm=%s run=%d root_fsync=%d "
      "data_sectors=%u pages=%u commits=%u tails=%u force_events=%u "
      "log_syncs=%u transaction_events=%u full_commits=%u preflush=%u fua=%u "
      "reported_meta_bios=%u reported_meta_sectors=%u context_wall=%s\n",
      FilesystemName(spec.filesystem), spec.directories,
      spec.unlink_rename ? "creates-unlink-rename" : "creates",
      ArmName(spec.arm), run, result.root_fsync, c.bios.data_sectors, c.pages,
      c.commits, c.tails, c.forces, c.log_syncs, c.transaction_events,
      c.full_commits, c.bios.preflush, c.bios.fua, c.bios.meta_bios,
      c.bios.meta_sectors, absl::FormatDuration(result.wall));
}

absl::Status RunCase(const SyncCase &spec) {
  absl::PrintF("SYNC_BEGIN fs=%s N=%d case=%s arm=%s\n",
               FilesystemName(spec.filesystem), spec.directories,
               spec.unlink_rename ? "creates-unlink-rename" : "creates",
               ArmName(spec.arm));
  ASSIGN_OR_RETURN(auto a, Measure(spec));
  ASSIGN_OR_RETURN(auto b, Measure(spec));
  RETURN_IF_ERROR(EqualExactSyncCounts(spec, a.counts, b.counts));
  Report(spec, 1, a);
  Report(spec, 2, b);
  absl::PrintF("SYNC_EQUAL exact_counts=yes ext4_bound=checked\n");
  return absl::OkStatus();
}

absl::Status SetUpGuest() {
  // Reuse the archive built for guest/init's RAM disks, not host mkfs tools.
  RETURN_IF_ERROR(
      RunCommand({"/bin/sh", "-c",
                  "cd / && gzip -dc /test/data/fstools_cpio | cpio -id"}));
  RETURN_IF_ERROR(BackingUmount2("/tmp/test_tmpdir", 0));
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, kMount, kDirMode));
  ASSIGN_OR_RETURN(auto cache,
                   ReadFileToString("/sys/block/vdb/queue/write_cache"));
  if (cache != "write back\n") {
    return FailedPreconditionErrorBuilder()
           << "write-cache precondition: " << cache;
  }
  // Modules are loaded by guest/init, before these sysctls and the first XFS
  // mount.
  for (auto [path, value] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           {kWritebackSysctl, kWakePeriods[0]},
           {"/proc/sys/vm/dirty_expire_centisecs", "360000"},
           {"/proc/sys/vm/dirty_background_ratio", "90"},
           {"/proc/sys/vm/dirty_ratio", "95"},
           {"/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"},
           {"/proc/sys/fs/xfs/speculative_prealloc_lifetime", "86400"}}) {
    RETURN_IF_ERROR(Write(path, value));
  }
  return absl::OkStatus();
}

// The guest's set-up, once: every test of the process runs in the same guest.
const absl::Status &GuestReady() {
  static const absl::NoDestructor<absl::Status> kReady(SetUpGuest());
  return *kReady;
}

// Arms per filesystem: the commit arm is btrfs only -- its ioctls are btrfs
// ioctls (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync, Linux v6.18).
std::vector<SyncArm> ArmsFor(SyncFilesystem filesystem) {
  if (filesystem == SyncFilesystem::kBtrfs) {
    return {SyncArm::kFsync, SyncArm::kSyncfs, SyncArm::kCommit};
  }
  return {SyncArm::kFsync, SyncArm::kSyncfs};
}

// The cell's name in the list of skipped cells: "btrfs N=10000 creates
// arm=A" -- the SYNC_SKIP line's values without the "fs=" and "case="
// names.
std::string CellName(const SyncCase &spec) {
  return absl::StrCat(
      FilesystemName(spec.filesystem), " N=", spec.directories,
      spec.unlink_rename ? " creates-unlink-rename" : " creates",
      " arm=", ArmName(spec.arm));
}

// A fail-closed precondition a cell trips is reported as SYNC_SKIP and the
// remaining cells still run: one tripped cell must not hide the other arms'
// measurements. The test fails and names each.
absl::Status RunOrSkip(const SyncCase &spec, const absl::Status &status,
                       std::vector<std::string> &skipped) {
  if (!absl::IsFailedPrecondition(status)) {
    RETURN_IF_ERROR(status);
    return absl::OkStatus();
  }
  absl::PrintF("SYNC_SKIP fs=%s N=%d case=%s arm=%s %s\n",
               FilesystemName(spec.filesystem), spec.directories,
               spec.unlink_rename ? "creates-unlink-rename" : "creates",
               ArmName(spec.arm), status.ToString());
  skipped.push_back(CellName(spec));
  return absl::OkStatus();
}

// The cells no count was taken for.
absl::StatusOr<std::vector<std::string>> RunMatrix() {
  RETURN_IF_ERROR(GuestReady());
  std::vector<std::string> skipped;
  for (auto filesystem :
       {SyncFilesystem::kExt4, SyncFilesystem::kXfs, SyncFilesystem::kBtrfs}) {
    for (size_t directories : std::vector<size_t>{1, 100, 10000}) {
      for (bool unlink_rename : {false, true}) {
        for (SyncArm arm : ArmsFor(filesystem)) {
          SyncCase spec{.filesystem = filesystem,
                        .directories = directories,
                        .client_pages = kClientPages,
                        .arm = arm,
                        .unlink_rename = unlink_rename};
          RETURN_IF_ERROR(RunOrSkip(spec, RunCase(spec), skipped));
        }
      }
    }
  }
  return skipped;
}

std::string_view ShapeName(const SyncCase &spec) {
  switch (spec.shape) {
    case SyncShape::kDirectories:
      return "directories";
    case SyncShape::kNewFiles:
      return spec.drop_inodes ? "new-files-dropped" : "new-files";
    case SyncShape::kChmodFiles:
      return "chmod-files";
  }
  return "unknown";
}

std::string_view StateName(SyncState state) {
  return state == SyncState::kRightAfter ? "right-after" : "written-back";
}

// The numbers a run reports, without its time: what two runs are compared on.
std::string Row(const SyncCounts &c) {
  return absl::StrFormat(
      "read_bios=%u read_sectors=%u write_sectors=%u data_sectors=%u "
      "meta_sectors=%u preflush=%u fua=%u log_syncs=%u commits=%u tails=%u "
      "forces=%u full_commits=%u transaction_events=%u pages=%u "
      "after_write_sectors=%u after_preflush=%u after_fua=%u "
      "after_full_commits=%u",
      c.bios.read_bios, c.bios.read_sectors,
      c.bios.data_sectors + c.bios.meta_sectors, c.bios.data_sectors,
      c.bios.meta_sectors, c.bios.preflush, c.bios.fua, c.log_syncs, c.commits,
      c.tails, c.forces, c.full_commits, c.transaction_events, c.pages,
      c.after.data_sectors + c.after.meta_sectors, c.after.preflush,
      c.after.fua, c.after_full_commits);
}

std::string CaseLabel(const SyncCase &spec) {
  return absl::StrFormat("fs=%s shape=%s state=%s N=%d arm=%s",
                         FilesystemName(spec.filesystem), ShapeName(spec),
                         StateName(spec.state), Count(spec), ArmName(spec.arm));
}

// Repetitions of a measured case. The counts are printed for each; only what
// the kernel source makes certain is a verdict (CheckSyncCounts).
constexpr size_t kRuns = 3;

void RunShape(const SyncCase &spec, std::vector<std::string> &failures) {
  std::vector<std::string> rows;
  for (size_t run = 1; run <= kRuns; ++run) {
    absl::StatusOr<Result> result = Measure(spec);
    if (!result.ok()) {
      absl::PrintF("SYNC_FAIL %s run=%d %s\n", CaseLabel(spec), run,
                   result.status().ToString());
      failures.push_back(
          absl::StrCat(CaseLabel(spec), ": ", result.status().ToString()));
      continue;
    }
    const Settled &z = result->settled;
    std::string row = Row(result->counts);
    absl::PrintF(
        "SYNC_COST2 %s run=%d %s wall=%s settle_passes=%d settle_bios=%u "
        "settle_requests=%u/%u journal_tid=%u/%u btrfs_generation=%u "
        "worker_runs=%u dirty_kb=%u writeback_kb=%u inodes=%u/%u\n",
        CaseLabel(spec), run, row, absl::FormatDuration(result->wall), z.passes,
        z.bios, z.requests_issued, z.requests_completed, z.journal_tid,
        z.journal_committed_tid, z.btrfs_generation, z.worker_runs, z.dirty_kb,
        z.writeback_kb, result->inodes_before, result->inodes_after);
    rows.push_back(row);
    absl::Status verdict = CheckSyncCounts(spec, result->counts);
    if (!verdict.ok()) {
      failures.push_back(
          absl::StrCat(CaseLabel(spec), ": ", verdict.ToString()));
    }
  }
  bool same =
      absl::c_all_of(rows, [&](const std::string &r) { return r == rows[0]; });
  absl::PrintF("SYNC_SAME %s runs=%d identical=%s\n", CaseLabel(spec),
               static_cast<int>(rows.size()),
               IdenticalWord(rows.size(), kRuns, same));
}

constexpr std::array<size_t, 3> kSizes = {1, 100, 10000};

SyncCase ShapeCase(SyncFilesystem filesystem, SyncShape shape, SyncState state,
                   size_t n, SyncArm arm, bool drop_inodes = false) {
  SyncCase spec{
      .filesystem = filesystem,
      .directories = shape == SyncShape::kDirectories ? n : 0,
      .client_pages = shape == SyncShape::kDirectories ? kClientPages : 0,
      .arm = arm,
      .unlink_rename = false,
      .shape = shape,
      .state = state,
      .files = shape == SyncShape::kDirectories ? 0 : n,
      .drop_inodes = drop_inodes};
  return spec;
}

// All the cells of one shape on one filesystem, in `states`.
// The arms of a file shape (docs/plan/notes/sync-timer-design-2026-12-23.md):
// the calls step 2 makes on each filesystem, and the one syncfs, which is what
// the code does today and the measure for the rest. A directory shape keeps
// the original arms.
std::vector<SyncArm> AllArmsFor(SyncFilesystem filesystem, SyncShape shape) {
  if (shape == SyncShape::kDirectories) return ArmsFor(filesystem);
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      return {SyncArm::kSyncfs, SyncArm::kRangeThenRoot};
    case SyncFilesystem::kXfs:
      return {SyncArm::kFsync, SyncArm::kSyncfs};
    case SyncFilesystem::kBtrfs:
      // A chmod writes no file: the design's arm is the commit alone.
      if (shape == SyncShape::kChmodFiles) {
        return {SyncArm::kSyncfs, SyncArm::kCommit};
      }
      return {SyncArm::kSyncfs, SyncArm::kFsyncThenCommit,
              SyncArm::kRangeCommitFsyncCommit};
  }
  return {};
}

std::vector<std::string> RunShapeMatrix(SyncFilesystem filesystem,
                                        SyncShape shape,
                                        const std::vector<SyncState> &states,
                                        bool drop_inodes = false) {
  std::vector<std::string> failures;
  if (!GuestReady().ok()) {
    failures.push_back(GuestReady().ToString());
    return failures;
  }
  for (SyncState state : states) {
    for (size_t n : kSizes) {
      for (SyncArm arm : AllArmsFor(filesystem, shape)) {
        RunShape(ShapeCase(filesystem, shape, state, n, arm, drop_inodes),
                 failures);
      }
    }
  }
  return failures;
}

// Whether a file created in a filesystem just mounted queues the flusher's
// work, which runs beside the rest of a case's set-up and writes what it finds
// there: with vm.dirty_writeback_centisecs at 0 the first dirty inode of a bdi
// queues it with no delay (fs/fs-writeback.c, wb_wakeup_delayed), and before
// Linux 6.18 a bdi without a history is over its background threshold with one
// page (mm/page-writeback.c, wb_bg_dirty_limits).
absl::StatusOr<bool> AFirstFileWakesTheFlusher(SyncFilesystem filesystem) {
  RETURN_IF_ERROR(Format(filesystem));
  RETURN_IF_ERROR(Mount(filesystem, kLongCommitSeconds));
  absl::Cleanup unmount = [] { BackingUmount2(kMount, 0).IgnoreError(); };
  RETURN_IF_ERROR(NewInstance(kSettleInstance));
  absl::Cleanup tracing = [] { RemoveInstance(kSettleInstance); };
  Tracefs tracefs(kSettleInstance);
  RETURN_IF_ERROR(
      Write(tracefs.Path("events/workqueue/workqueue_queue_work/enable"), "1"));
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "1"));
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::kCwd, kMount, O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(Create(root, "first"));
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
  ASSIGN_OR_RETURN(std::string trace, ReadFileToString(tracefs.Path("trace")));
  return absl::StrContains(trace, "function=wb_workfn");
}

TEST(SyncPointCostTest, TheFirstFileOfAMountWakesNoFlusher) {
  ASSERT_THAT(GuestReady(), absl_testing::IsOk());
  for (SyncFilesystem filesystem :
       {SyncFilesystem::kExt4, SyncFilesystem::kXfs, SyncFilesystem::kBtrfs}) {
    EXPECT_THAT(AFirstFileWakesTheFlusher(filesystem),
                absl_testing::IsOkAndHolds(false))
        << FilesystemName(filesystem);
  }
}

TEST(SyncPointCostTest, Ext4NewFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kNewFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, Ext4NewFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, Ext4ChmodFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kChmodFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, Ext4ChmodFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kChmodFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsNewFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kNewFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsNewFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsChmodFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kChmodFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsChmodFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kChmodFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsNewFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kNewFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsNewFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsChmodFilesRightAfter) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kChmodFiles,
                             {SyncState::kRightAfter}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsChmodFilesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kChmodFiles,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, Ext4DirectoriesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kDirectories,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsDirectoriesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kDirectories,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsDirectoriesWrittenBack) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kDirectories,
                             {SyncState::kWrittenBack}),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, Ext4NewFilesDroppedInodes) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kExt4, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}, true),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, XfsNewFilesDroppedInodes) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kXfs, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}, true),
              testing::IsEmpty());
}
TEST(SyncPointCostTest, BtrfsNewFilesDroppedInodes) {
  EXPECT_THAT(RunShapeMatrix(SyncFilesystem::kBtrfs, SyncShape::kNewFiles,
                             {SyncState::kWrittenBack}, true),
              testing::IsEmpty());
}

TEST(SyncPointCostTest, MatrixHasIdenticalExactCountsInTwoFreshRuns) {
  EXPECT_THAT(RunMatrix(), absl_testing::IsOkAndHolds(testing::IsEmpty()));
}

// A syncfs puts the changes in the log, so their items are in the AIL with no
// page dirty and no request in flight. A drain ends only when the log worker's
// push has written them.
TEST(SyncPointCostTest, AnXfsDrainEndsWithAnEmptyAil) {
  ASSERT_THAT(GuestReady(), absl_testing::IsOk());
  constexpr size_t kFiles = 100;
  SyncCase spec = ShapeCase(SyncFilesystem::kXfs, SyncShape::kChmodFiles,
                            SyncState::kWrittenBack, kFiles, SyncArm::kSyncfs);
  ASSERT_THAT(Format(spec.filesystem), absl_testing::IsOk());
  ASSERT_THAT(Mount(spec.filesystem, kShortCommitSeconds),
              absl_testing::IsOk());
  absl::Cleanup unmount = [] {
    EXPECT_THAT(BackingUmount2(kMount, 0), absl_testing::IsOk());
  };
  ASSERT_OK_AND_ASSIGN(auto work, Baseline(spec));
  ASSERT_OK_AND_ASSIGN(auto disk, syscalls::stat(kDevice));
  Settle settle(spec.filesystem, major(disk.st_rdev), minor(disk.st_rdev),
                work.root, false);
  ASSERT_THAT(settle.Start(), absl_testing::IsOk());
  ASSERT_THAT(Dirty(spec, work), absl_testing::IsOk());
  ASSERT_THAT(BackingSyncfs(work.root), absl_testing::IsOk());
  ASSERT_THAT(settle.DrainUntilClean(), absl_testing::IsOk());
  EXPECT_EQ(settle.ItemsInAil(), 0);
}

}  // namespace
}  // namespace dcfs
