// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measurement protocol: docs/plan/notes/sync-point-counts-2026-11-07.md, S4.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/kernel_release.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flight_reader.h"
#include "test/qemu/guest/sync_point_counts.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

// Workload sizes from the measurement note, S4.1. The trace buffer is a
// capacity, not a deciding measure: loss is checked before parsing every run.
constexpr int kClientPages = 1024;
constexpr size_t kPageBytes = 4096;
constexpr int kTraceKb = 65536;
constexpr std::string_view kMount = "/sync-point";
constexpr std::string_view kDevice = "/dev/vdb";
constexpr std::string_view kInstance = "sync_point_cost";
// Descriptors outside the directory set: client, root, tracefs and harness.
constexpr rlim_t kDescriptorMargin = 64;
// The kprobe_events group of this benchmark's dynamic events.
constexpr std::string_view kProbeGroup = "dcfs_sp";

absl::Status RaiseDescriptorLimit(int directories) {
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
      break;
    }
    case SyncFilesystem::kBtrfs:
      command.insert(command.end(), {"/opt/fstools/usr/sbin/mkfs.btrfs", "-f"});
      break;
  }
  command.emplace_back(kDevice);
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

absl::Status Mount(SyncFilesystem filesystem) {
  std::string type(FilesystemName(filesystem));
  std::string options;
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      options = "commit=3600,noinit_itable,no_prefetch_block_bitmaps,nodiscard";
      break;
    case SyncFilesystem::kXfs:
      options = "nodiscard";
      break;
    case SyncFilesystem::kBtrfs:
      options = "commit=3600,nodiscard";
      break;
  }
  std::string device(kDevice);
  return backing::BackingMount(device.c_str(), kMount, type.c_str(), 0,
                               options.c_str());
}

absl::Status Create(const FileDescriptor &directory, std::string_view name) {
  return backing::BackingOpenat(DirFd(directory), name,
                                O_CREAT | O_EXCL | O_RDWR, kFileMode)
      .status();
}

struct Workload {
  FileDescriptor root;
  FileDescriptor client;
  std::vector<FileDescriptor> directories;
};

absl::StatusOr<Workload> Baseline(const SyncCase &spec) {
  Workload work;
  ASSIGN_OR_RETURN(work.root,
                   backing::BackingOpenat(DirFd::Cwd(), kMount, O_DIRECTORY));
  ASSIGN_OR_RETURN(work.client,
                   backing::BackingOpenat(DirFd(work.root), "client",
                                          O_CREAT | O_RDWR, kFileMode));
  std::string data(kClientPages * kPageBytes, 'a');
  ASSIGN_OR_RETURN(
      size_t written,
      backing::BackingPwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short baseline write";
  }
  for (int i = 0; i < spec.directories; ++i) {
    std::string name = absl::StrCat("dir-", i);
    RETURN_IF_ERROR(backing::BackingMkdirat(DirFd(work.root), name, kDirMode));
    ASSIGN_OR_RETURN(auto directory, backing::BackingOpenat(DirFd(work.root),
                                                            name, O_DIRECTORY));
    work.directories.push_back(std::move(directory));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(Create(first, "unlink"));
    RETURN_IF_ERROR(backing::BackingLinkat(DirFd(first), "unlink", DirFd(first),
                                           "kept", 0));
    RETURN_IF_ERROR(Create(first, "rename"));
  }
  RETURN_IF_ERROR(backing::BackingSyncfs(work.root));
  return work;
}

absl::Status Dirty(const SyncCase &spec, const Workload &work) {
  for (const auto &directory : work.directories) {
    RETURN_IF_ERROR(Create(directory, "created"));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(backing::BackingUnlinkat(DirFd(first), "unlink", 0));
    RETURN_IF_ERROR(backing::BackingRenameat2(DirFd(first), "rename",
                                              DirFd(first), "renamed", 0));
  }
  std::string data(kClientPages * kPageBytes, 'b');
  ASSIGN_OR_RETURN(
      size_t written,
      backing::BackingPwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short dirty write";
  }
  return absl::OkStatus();
}

// Appends one command to kprobe_events: an O_TRUNC open would release every
// probe, including one another instance's enabled event still holds
// (kernel/trace/trace_dynevent.c:201, dyn_events_release_all, Linux v6.18; the
// recorder note's EBUSY). test/qemu/cost_attribution_main.cc:StartTracing
// appends the same way.
absl::Status AppendProbe(std::string_view command) {
  ASSIGN_OR_RETURN(
      auto fd, backing::BackingOpenat(DirFd::Cwd(),
                                      absl::StrCat(kTracing, "/kprobe_events"),
                                      O_WRONLY | O_APPEND, kFileMode));
  RETURN_IF_ERROR(
      backing::BackingWrite(fd, command.data(), command.size()).status())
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

struct Result {
  SyncCounts counts;
  absl::Duration wall;
  bool root_fsync;
};

absl::StatusOr<Result> Measure(const SyncCase &spec) {
  RETURN_IF_ERROR(RaiseDescriptorLimit(spec.directories));
  RETURN_IF_ERROR(Format(spec.filesystem));
  RETURN_IF_ERROR(Mount(spec.filesystem));
  absl::Cleanup unmount = [] {
    backing::BackingUmount2(kMount, 0).IgnoreError();
  };
  ASSIGN_OR_RETURN(auto work, Baseline(spec));
  ASSIGN_OR_RETURN(auto dev_stat, syscalls::stat(kDevice));
  unsigned disk_major = major(dev_stat.st_rdev);
  unsigned disk_minor = minor(dev_stat.st_rdev);
  ASSIGN_OR_RETURN(std::string bdi,
                   BdiName(spec.filesystem, disk_major, disk_minor));
  ASSIGN_OR_RETURN(auto fs, backing::BackingFstatfs(work.root));
  ASSIGN_OR_RETURN(auto kernel, syscalls::uname());
  bool root_fsync = !SyncfsFailsOnStoppedSource(kernel.release, fs.f_type);
  Tracefs tracefs(kInstance);
  ASSIGN_OR_RETURN(auto probes, SetUpTrace(tracefs, spec.filesystem, disk_major,
                                           disk_minor));
  // The instance goes first: while an instance's enabled event holds a probe,
  // removing it fails
  // (test/qemu/guest/flight_probe_test.cc:KprobeOnVfsRenameNamesBothEntries).
  absl::Cleanup tracing = [&] {
    RemoveInstance(kInstance);
    for (const auto &probe : probes) {
      (void)AppendProbe(absl::StrCat("-:", kProbeGroup, "/", probe, "\n"));
    }
  };
  RETURN_IF_ERROR(Dirty(spec, work));
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_begin"));
  ASSIGN_OR_RETURN(auto start, syscalls::clock_gettime(CLOCK_MONOTONIC));
  if (spec.arm == SyncArm::kSyncfs) {
    // dcfs/backing.cc:SyncBacking and SyncfsMadeDurable, without cache work.
    RETURN_IF_ERROR(backing::BackingSyncfs(work.root));
    ASSIGN_OR_RETURN(auto vfs, backing::BackingFstatvfs(work.root));
    if ((vfs.f_flag & ST_RDONLY) != 0) {
      return FailedPreconditionErrorBuilder() << "backing went read-only";
    }
    if (root_fsync) RETURN_IF_ERROR(backing::BackingFsync(work.root));
  } else if (spec.arm == SyncArm::kCommit) {
    // BTRFS_IOC_START_SYNC attaches the running transaction and commits it
    // asynchronously (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync;
    // fs/btrfs/transaction.c:1968, btrfs_commit_transaction_async, Linux
    // v6.18); BTRFS_IOC_WAIT_SYNC waits for that transid
    // (fs/btrfs/ioctl.c:3121, btrfs_ioctl_wait_sync;
    // fs/btrfs/transaction.c:995, btrfs_wait_for_commit). With no running
    // transaction START_SYNC returns the last committed transid, WAIT_SYNC
    // returns immediately, and the zero-commit window fails closed in
    // sync_point_counts.cc:CheckBtrfs.
    uint64_t transid = 0;
    RETURN_IF_ERROR(
        backing::BackingIoctl(work.root, BTRFS_IOC_START_SYNC, &transid)
            .status())
        << "while starting btrfs sync";
    RETURN_IF_ERROR(
        backing::BackingIoctl(work.root, BTRFS_IOC_WAIT_SYNC, &transid)
            .status())
        << "while waiting for btrfs transid " << transid;
  } else {
    for (size_t i = 0; i < work.directories.size(); ++i) {
      RETURN_IF_ERROR(backing::BackingFsync(work.directories[i]));
      if (i == 0) {
        RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "first_done"));
      }
    }
  }
  ASSIGN_OR_RETURN(auto end, syscalls::clock_gettime(CLOCK_MONOTONIC));
  auto wall =
      absl::DurationFromTimespec(end) - absl::DurationFromTimespec(start);
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_end"));
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
  RETURN_IF_ERROR(CheckLoss(tracefs));
  RETURN_IF_ERROR(CheckProbeMisses(probes));
  ASSIGN_OR_RETURN(auto trace, ReadFileToString(tracefs.Path("trace")));
  ASSIGN_OR_RETURN(auto counts, ParseSyncTrace(trace, spec, bdi));
  return Result{.counts = counts,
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
  RETURN_IF_ERROR(backing::BackingUmount2("/tmp/test_tmpdir", 0));
  RETURN_IF_ERROR(backing::BackingMkdirat(DirFd::Cwd(), kMount, kDirMode));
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
           {"/proc/sys/vm/dirty_writeback_centisecs", "0"},
           {"/proc/sys/vm/dirty_expire_centisecs", "360000"},
           {"/proc/sys/vm/dirty_background_ratio", "90"},
           {"/proc/sys/vm/dirty_ratio", "95"},
           {"/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"},
           {"/proc/sys/fs/xfs/speculative_prealloc_lifetime", "86400"}}) {
    RETURN_IF_ERROR(Write(path, value));
  }
  return absl::OkStatus();
}

// Arms per filesystem: the commit arm is btrfs only -- its ioctls are btrfs
// ioctls (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync, Linux v6.18).
std::vector<SyncArm> ArmsFor(SyncFilesystem filesystem) {
  if (filesystem == SyncFilesystem::kBtrfs) {
    return {SyncArm::kFsync, SyncArm::kSyncfs, SyncArm::kCommit};
  }
  return {SyncArm::kFsync, SyncArm::kSyncfs};
}

// The cell's name in the deferred-failure list: "btrfs N=10000 creates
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
// measurements. The matrix then judges the tripped cells against the known
// ones (JudgeTrippedCells), so that a cell that starts or stops tripping
// fails the test and is named.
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

// The cells that trip a fail-closed guard, so that no count is taken for
// them, and are expected to: each entry is a cell the guard refuses for the
// reason given. The matrix fails if the set of tripped cells changes (a cell
// starting, or ceasing, to trip). They trip the same way at every run,
// emulated or under KVM (docs/plan/notes/sync-point-cost-2026-11-10.md,
// "Checks that tripped").
std::vector<std::string> KnownTrippedCells() {
  // Both are btrfs, arm A (N x fsync(dir_fd)), at N = 10,000, with either mix
  // of operations. btrfs_preempt_reclaim_metadata_space, a worker the guard
  // CheckWorker refuses, runs inside the sync window: 10,000 directory
  // mutations and then 10,000 directory fsyncs, with no transaction commit,
  // keep enough metadata reserved for need_preemptive_reclaim to queue it
  // (fs/btrfs/space-info.c, need_preemptive_reclaim, Linux v6.18). A commit
  // before the window would release the reservation and make the cells
  // measurable.
  return {"btrfs N=10000 creates arm=A",
          "btrfs N=10000 creates-unlink-rename arm=A"};
}

absl::Status RunMatrix() {
  RETURN_IF_ERROR(SetUpGuest());
  std::vector<std::string> skipped;
  for (auto filesystem :
       {SyncFilesystem::kExt4, SyncFilesystem::kXfs, SyncFilesystem::kBtrfs}) {
    for (int directories : {1, 100, 10000}) {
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
  return JudgeTrippedCells(skipped, KnownTrippedCells());
}

TEST(SyncPointCostTest, MatrixHasIdenticalExactCountsInTwoFreshRuns) {
  EXPECT_THAT(RunMatrix(), absl_testing::IsOk());
}

}  // namespace
}  // namespace dcfs
