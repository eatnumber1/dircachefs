// SPDX-License-Identifier: MIT
// Measurement protocol: docs/plan/notes/sync-point-counts-2026-11-07.md, S4.
#include <bits/time.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#include <algorithm>
#include <cstddef>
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

namespace dcfs::testonly {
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

absl::Status Format(SyncFilesystem filesystem) {
  std::vector<std::string> command = {"/opt/fstools/lib/ld-musl-x86_64.so.1",
                                      "--library-path",
                                      "/opt/fstools/lib:/opt/fstools/usr/lib"};
  switch (filesystem) {
    case SyncFilesystem::kExt4:
      // The default 64 MiB journal leaked a commit at 10,000 mutations.
      // fs/jbd2/journal.c:1411, jbd2_journal_get_max_txn_bufs (Linux v7.3-rc7)
      // scales the transaction capacity with journal size; S4.3 still checks
      // it.
      command.insert(command.end(), {"/opt/fstools/sbin/mke2fs", "-t", "ext4",
                                     "-F", "-J", "size=256", "-E",
                                     "lazy_itable_init=0,lazy_journal_init=0"});
      break;
    case SyncFilesystem::kXfs:
      command.insert(command.end(),
                     {"/opt/fstools/sbin/mkfs.xfs", "-f", "-l", "size=256m"});
      break;
    case SyncFilesystem::kBtrfs:
      command.insert(command.end(), {"/opt/fstools/sbin/mkfs.btrfs", "-f"});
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
  return backing::Mount(device.c_str(), kMount, type.c_str(), 0,
                        options.c_str());
}

absl::Status Create(const FileDescriptor &directory, std::string_view name) {
  return backing::Openat(DirFd(directory), name, O_CREAT | O_EXCL | O_RDWR,
                         kFileMode)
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
                   backing::Openat(DirFd::Cwd(), kMount, O_DIRECTORY));
  ASSIGN_OR_RETURN(work.client, backing::Openat(DirFd(work.root), "client",
                                                O_CREAT | O_RDWR, kFileMode));
  std::string data(kClientPages * kPageBytes, 'a');
  ASSIGN_OR_RETURN(size_t written,
                   backing::Pwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short baseline write";
  }
  for (int i = 0; i < spec.directories; ++i) {
    std::string name = absl::StrCat("dir-", i);
    RETURN_IF_ERROR(backing::Mkdirat(DirFd(work.root), name, kDirMode));
    ASSIGN_OR_RETURN(auto directory,
                     backing::Openat(DirFd(work.root), name, O_DIRECTORY));
    work.directories.push_back(std::move(directory));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(Create(first, "unlink"));
    RETURN_IF_ERROR(
        backing::Linkat(DirFd(first), "unlink", DirFd(first), "kept", 0));
    RETURN_IF_ERROR(Create(first, "rename"));
  }
  RETURN_IF_ERROR(backing::Syncfs(work.root));
  return work;
}

absl::Status Dirty(const SyncCase &spec, const Workload &work) {
  for (const auto &directory : work.directories) {
    RETURN_IF_ERROR(Create(directory, "created"));
  }
  if (spec.unlink_rename) {
    const auto &first = work.directories.front();
    RETURN_IF_ERROR(backing::Unlinkat(DirFd(first), "unlink", 0));
    RETURN_IF_ERROR(
        backing::Renameat2(DirFd(first), "rename", DirFd(first), "renamed", 0));
  }
  std::string data(kClientPages * kPageBytes, 'b');
  ASSIGN_OR_RETURN(size_t written,
                   backing::Pwrite(work.client, data.data(), data.size(), 0));
  if (written != data.size()) {
    return InternalErrorBuilder() << "short dirty write";
  }
  return absl::OkStatus();
}

absl::Status SetUpTrace(const Tracefs &tracefs, SyncFilesystem filesystem,
                        unsigned device_major, unsigned device_minor) {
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
      events.insert(events.end(), {"btrfs/btrfs_sync_log_enter",
                                   "btrfs/btrfs_transaction_commit",
                                   "btrfs/btrfs_work_sched"});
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
  return Write(tracefs.Path("tracing_on"), "1");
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
  absl::Cleanup unmount = [] { backing::Umount2(kMount, 0).IgnoreError(); };
  ASSIGN_OR_RETURN(auto work, Baseline(spec));
  ASSIGN_OR_RETURN(auto stat, backing::Fstat(work.root));
  ASSIGN_OR_RETURN(auto fs, backing::Fstatfs(work.root));
  ASSIGN_OR_RETURN(auto kernel, syscalls::uname());
  bool root_fsync = !SyncfsFailsOnStoppedSource(kernel.release, fs.f_type);
  Tracefs tracefs(kInstance);
  RETURN_IF_ERROR(SetUpTrace(tracefs, spec.filesystem, major(stat.st_dev),
                             minor(stat.st_dev)));
  absl::Cleanup tracing = [&] { RemoveInstance(kInstance); };
  RETURN_IF_ERROR(Dirty(spec, work));
  RETURN_IF_ERROR(Write(tracefs.Path("trace_marker"), "sync_begin"));
  ASSIGN_OR_RETURN(auto start, syscalls::clock_gettime(CLOCK_MONOTONIC));
  if (spec.syncfs) {
    // dcfs/backing.cc:SyncBacking and SyncfsMadeDurable, without cache work.
    RETURN_IF_ERROR(backing::Syncfs(work.root));
    ASSIGN_OR_RETURN(auto vfs, backing::Fstatvfs(work.root));
    if ((vfs.f_flag & ST_RDONLY) != 0) {
      return FailedPreconditionErrorBuilder() << "backing went read-only";
    }
    if (root_fsync) RETURN_IF_ERROR(backing::Fsync(work.root));
  } else {
    for (size_t i = 0; i < work.directories.size(); ++i) {
      RETURN_IF_ERROR(backing::Fsync(work.directories[i]));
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
  ASSIGN_OR_RETURN(auto trace, ReadFileToString(tracefs.Path("trace")));
  ASSIGN_OR_RETURN(
      auto counts,
      ParseSyncTrace(trace, spec,
                     absl::StrCat(major(stat.st_dev), ":", minor(stat.st_dev)),
                     syscalls::getpid()));
  return Result{
      .counts = counts, .wall = wall, .root_fsync = spec.syncfs && root_fsync};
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
      spec.syncfs ? "B" : "A", run, result.root_fsync, c.bios.data_sectors,
      c.pages, c.commits, c.tails, c.forces, c.log_syncs, c.transaction_events,
      c.full_commits, c.bios.preflush, c.bios.fua, c.bios.meta_bios,
      c.bios.meta_sectors, absl::FormatDuration(result.wall));
}

absl::Status RunCase(const SyncCase &spec) {
  absl::PrintF("SYNC_BEGIN fs=%s N=%d case=%s arm=%s\n",
               FilesystemName(spec.filesystem), spec.directories,
               spec.unlink_rename ? "creates-unlink-rename" : "creates",
               spec.syncfs ? "B" : "A");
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
  RETURN_IF_ERROR(backing::Umount2("/tmp/test_tmpdir", 0));
  RETURN_IF_ERROR(backing::Mkdirat(DirFd::Cwd(), kMount, kDirMode));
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

absl::Status RunMatrix() {
  RETURN_IF_ERROR(SetUpGuest());
  for (auto filesystem :
       {SyncFilesystem::kExt4, SyncFilesystem::kXfs, SyncFilesystem::kBtrfs}) {
    for (int directories : {1, 100, 10000}) {
      for (bool unlink_rename : {false, true}) {
        for (bool syncfs : {false, true}) {
          RETURN_IF_ERROR(RunCase({.filesystem = filesystem,
                                   .directories = directories,
                                   .client_pages = kClientPages,
                                   .syncfs = syncfs,
                                   .unlink_rename = unlink_rename}));
        }
      }
    }
  }
  return absl::OkStatus();
}

TEST(SyncPointCostTest, MatrixHasIdenticalExactCountsInTwoFreshRuns) {
  EXPECT_THAT(RunMatrix(), absl_testing::IsOk());
}

}  // namespace
}  // namespace dcfs::testonly
