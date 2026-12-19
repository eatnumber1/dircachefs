// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// russ's file server (F1548), booted three times under systemd: a btrfs pool
// at /mnt/btrfs with a subvolume and a second filesystem mounted below it,
// dcfs over the whole pool at /mnt/btrfs.cached, the subvolume and the
// submount bound natively over their names in dcfs's view, all from
// /etc/fstab, and an NFS export of /mnt/btrfs.cached with crossmnt that a
// loopback client reads and writes. Boot 1 builds it and reboots cleanly;
// boot 2 finds it as systemd brought it up and ends with a power cut; boot 3
// finds it after the cut; SnapRAID's names too (kSnapshots). Run once per
// boot by guest/systemd_run.sh (the oneshot unit the guest_binary names):
// every boot prints one "TEST ... PASS/FAIL" line per check.
#include <asm-generic/ioctls.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "dcfs/testonly/process.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

constexpr std::string_view kPool = "/mnt/btrfs";
constexpr std::string_view kCached = "/mnt/btrfs.cached";
constexpr std::string_view kNfs = "/mnt/nfs";
constexpr std::string_view kSubvolume = "subvol";
constexpr std::string_view kMedia = "media";
// The names dcfs.mountpoints names, each bound over its name in dcfs's view: an
// ordinary directory where snapshots of the pool are made and deleted
// natively, as SnapRAID 15.3 does, and a subvolume.
constexpr std::string_view kSnapshots = ".snapraid";
constexpr std::string_view kIgnored = "snapraid-ignore";
constexpr std::string_view kStateDir = "/var/lib/dcfs-test";
constexpr std::string_view kPoolDisk = "/dev/dcfs-scsi/sda";
constexpr std::string_view kMediaDisk = "/dev/dcfs-scsi/sdb";
// What the README gives for an export over binds of dcfs: crossmnt, so that
// knfsd shows what is mounted below the exported path, not the stub or the
// covered directory underneath.
constexpr std::string_view kExportOptions =
    "rw,fsid=1,no_subtree_check,no_root_squash,crossmnt";
constexpr std::string_view kExportsFile = "/etc/exports";
constexpr size_t kMaxHandleBytes = 128;
constexpr mode_t kDirMode = 0755;
// Files at the top of the pool beyond the named ones: enough that its
// directory spans many leaves of the btrfs tree, which a listing that reads
// the disk must fetch.
constexpr int kBulkFiles = 600;
// The directory of them: written by no boot but the first, so that what the
// recovery of an interrupted boot resets (the root of the pool, which the
// NFS write of boot 2 dirtied) is not what the warm check reads.
constexpr std::string_view kBulk = "bulk";
constexpr std::string_view kDropInDir =
    "/etc/systemd/system/dcfs-test.service.d";
// The third field of /sys/block/<disk>/stat is the sectors read.
constexpr size_t kSectorsReadField = 2;
constexpr size_t kTopFileBytes = 16;
constexpr std::string_view kRealSystemctl = "/usr/bin/systemctl";
constexpr std::string_view kWrapperPath = "/usr/local/sbin/systemctl";
constexpr std::string_view kWrapperTarget = "/usr/local/bin/deployment_systemd";
constexpr int kFirstBoot = 1;
constexpr int kCutBoot = 2;

std::string Join(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// What a check says: one line, read by run-qemu.sh.
class Report {
 public:
  bool Check(std::string_view name, const absl::Status &status) {
    if (status.ok()) {
      absl::PrintF("TEST %s PASS\n", name);
    } else {
      absl::PrintF("TEST %s FAIL (%s)\n", name, status.ToString());
      failed_ = true;
    }
    if (std::fflush(stdout) != 0) failed_ = true;
    return status.ok();
  }
  bool failed() const { return failed_; }

 private:
  bool failed_ = false;
};

// Runs `argv` (argv[0] is its path) and waits; its output goes to the console.
absl::Status Run(const std::vector<std::string> &argv) {
  return RunCommand(argv);
}

// Runs `argv` and returns its standard output without the final newline.
absl::StatusOr<std::string> RunCapture(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(argv[0], argv, Capture::kStdout));
  if (run.wait_status != 0) {
    return absl::InternalError(absl::StrCat(
        absl::StrJoin(argv, " "), " ", DescribeWaitStatus(run.wait_status)));
  }
  return std::string(absl::StripSuffix(run.output, "\n"));
}

absl::StatusOr<int> BootNumber() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    int boot = 0;
    if (absl::ConsumePrefix(&word, "dcfs_boot=") &&
        absl::SimpleAtoi(word, &boot)) {
      return boot;
    }
  }
  return absl::NotFoundError("no dcfs_boot= on the kernel command line");
}

// A file written whole and made durable.
absl::Status WriteDurably(std::string_view path, std::string_view text) {
  constexpr mode_t kMode = 0644;
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, kMode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t n, BackingWrite(fd, text.data(), text.size()));
    text.remove_prefix(n);
  }
  return BackingFsync(fd);
}

absl::Status FileIs(std::string_view path, std::string_view want) {
  ASSIGN_OR_RETURN(std::string got, ReadFileToString(path));
  if (got != want) {
    return absl::InternalError(
        absl::StrCat(path, " holds '", got, "', not '", want, "'"));
  }
  return absl::OkStatus();
}

// The directory holds exactly `want` (when `exact`) or at least it.
absl::Status ListingIs(std::string_view dir, std::vector<std::string> want,
                       bool exact) {
  ASSIGN_OR_RETURN(std::vector<std::string> got, ListDirectory(dir));
  absl::c_sort(want);
  bool ok = exact ? got == want : absl::c_includes(got, want);
  if (!ok) {
    return absl::InternalError(
        absl::StrCat(dir, " lists [", absl::StrJoin(got, " "), "], want ",
                     exact ? "exactly [" : "[", absl::StrJoin(want, " "), "]"));
  }
  return absl::OkStatus();
}

absl::Status FailsWith(const absl::Status &status,
                       std::initializer_list<int> errnos,
                       std::string_view what) {
  int got = StatusToErrno(status);
  for (int want : errnos) {
    if (got == want) return absl::OkStatus();
  }
  return absl::InternalError(
      absl::StrCat(what, " ended with errno ", got, ": ", status.ToString()));
}

absl::StatusOr<std::string> UnitOf(std::string_view path) {
  return RunCapture(
      {"/usr/bin/systemd-escape", "-p", "--suffix=mount", std::string(path)});
}

// The mounts of fstab, in the order they are made.
std::vector<std::string> MountPaths() {
  return {std::string(kPool),     Join(kPool, kMedia),
          std::string(kCached),   Join(kCached, kSubvolume),
          Join(kCached, kMedia),  Join(kCached, kSnapshots),
          Join(kCached, kIgnored)};
}

absl::Status StartMounts() {
  for (const std::string &path : MountPaths()) {
    ASSIGN_OR_RETURN(std::string unit, UnitOf(path));
    RETURN_IF_ERROR(Run({"/usr/bin/systemctl", "start", unit}));
  }
  return absl::OkStatus();
}

absl::Status MountsAreActive() {
  for (const std::string &path : MountPaths()) {
    ASSIGN_OR_RETURN(std::string unit, UnitOf(path));
    ASSIGN_OR_RETURN(
        ProgramRun run,
        RunProgram("/usr/bin/systemctl", {{"systemctl", "is-active", unit}},
                   Capture::kStdout));
    if (run.output != "active\n") {
      return absl::InternalError(
          absl::StrCat(unit, " is ", absl::StripSuffix(run.output, "\n")));
    }
  }
  return absl::OkStatus();
}

// A nofail mount is not ordered before local-fs.target, so the test's own unit
// would start while the mounts are still activating: order it after them
// (After=, not Wants=: a mount that failed at boot must still show).
absl::Status WriteAfterDropIn() {
  RETURN_IF_ERROR(Run({"/usr/bin/mkdir", "-p", std::string(kDropInDir)}));
  std::vector<std::string> units;
  for (const std::string &path : MountPaths()) {
    ASSIGN_OR_RETURN(std::string unit, UnitOf(path));
    units.push_back(unit);
  }
  return WriteStringToFile(
      Join(kDropInDir, "after.conf"),
      absl::StrCat("[Unit]\nAfter=", absl::StrJoin(units, " "), "\n"));
}

// fstab as russ has it: the pool and the submount by UUID, dcfs over the
// whole pool with dcfs.mountpoints naming SnapRAID's two names (once each:
// mount options are split at commas), and the four native binds over their
// names in dcfs's view.
absl::Status WriteFstab() {
  ASSIGN_OR_RETURN(std::string pool,
                   RunCapture({"/usr/sbin/blkid", "-s", "UUID", "-o", "value",
                               std::string(kPoolDisk)}));
  ASSIGN_OR_RETURN(std::string media,
                   RunCapture({"/usr/sbin/blkid", "-s", "UUID", "-o", "value",
                               std::string(kMediaDisk)}));
  std::string pool_requires =
      absl::StrCat("x-systemd.requires-mounts-for=", kPool);
  RETURN_IF_ERROR(WriteAfterDropIn());
  return WriteStringToFile(
      "/etc/fstab",
      absl::StrCat(
          "UUID=", pool, " ", kPool, " btrfs defaults 0 0\n", "UUID=", media,
          " ", Join(kPool, kMedia), " ext4 defaults 0 0\n", kPool, " ", kCached,
          " dcfs ", pool_requires,
          ",x-systemd.requires-mounts-for=/var/lib/dcfs,",
          "dcfs.cache_db=/var/lib/dcfs/btrfs.db,dcfs.stderrthreshold=0,",
          "dcfs.mountpoints=", kSnapshots, ",dcfs.mountpoints=", kIgnored, ",",
          "nofail 0 0\n", Join(kPool, kSubvolume), " ",
          Join(kCached, kSubvolume), " none bind,", pool_requires,
          ",nofail 0 0\n", Join(kPool, kMedia), " ", Join(kCached, kMedia),
          " none bind,", pool_requires, ",nofail 0 0\n",
          Join(kPool, kSnapshots), " ", Join(kCached, kSnapshots),
          " none bind,", pool_requires, ",nofail 0 0\n", Join(kPool, kIgnored),
          " ", Join(kCached, kIgnored), " none bind,", pool_requires,
          ",nofail 0 0\n"));
}

// Boot 1: the pool with its files, the subvolume, the covered directory and
// the submount, then every mount through systemd.
absl::Status Build() {
  RETURN_IF_ERROR(
      Run({"/usr/bin/mkdir", "-p", std::string(kPool), std::string(kCached),
           std::string(kNfs), std::string(kStateDir)}));
  RETURN_IF_ERROR(WriteFstab());
  RETURN_IF_ERROR(Run({"/usr/bin/systemctl", "daemon-reload"}));
  ASSIGN_OR_RETURN(std::string pool_unit, UnitOf(kPool));
  RETURN_IF_ERROR(Run({"/usr/bin/systemctl", "start", pool_unit}));
  RETURN_IF_ERROR(WriteDurably(Join(kPool, "top.txt"), "top"));
  RETURN_IF_ERROR(BackingMkdirat(DirFd::Cwd(), Join(kPool, kBulk), kDirMode));
  for (int i = 0; i < kBulkFiles; ++i) {
    RETURN_IF_ERROR(WriteStringToFile(
        Join(Join(kPool, kBulk), absl::StrFormat("bulk-%04d", i)), "b"));
  }
  for (std::string_view name : {kSubvolume, kIgnored}) {
    btrfs_ioctl_vol_args args = {};
    name.copy(args.name, sizeof(args.name) - 1);
    ASSIGN_OR_RETURN(FileDescriptor top, BackingOpenat(DirFd::Cwd(), kPool,
                                                       O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(top, &args).status());
  }
  RETURN_IF_ERROR(WriteDurably(Join(Join(kPool, kSubvolume), "inside"),
                               "inside the subvolume"));
  RETURN_IF_ERROR(
      WriteDurably(Join(Join(kPool, kIgnored), "ignored"), "not in parity"));
  RETURN_IF_ERROR(
      BackingMkdirat(DirFd::Cwd(), Join(kPool, kSnapshots), kDirMode));
  // The covered directory of the submount: a file only dcfs's view of the
  // pool, not the mounted filesystem, has.
  std::string media = Join(kPool, kMedia);
  RETURN_IF_ERROR(BackingMkdirat(DirFd::Cwd(), media, kDirMode));
  RETURN_IF_ERROR(WriteDurably(Join(media, "covered"), "the covered one"));
  ASSIGN_OR_RETURN(std::string media_unit, UnitOf(media));
  RETURN_IF_ERROR(Run({"/usr/bin/systemctl", "start", media_unit}));
  RETURN_IF_ERROR(WriteDurably(Join(media, "ext4-file"), "from the ext4"));
  RETURN_IF_ERROR(Run({"/usr/bin/sync"}));
  return StartMounts();
}

// The reads the disk of the pool has served, in sectors.
absl::StatusOr<uint64_t> SectorsRead(std::string_view disk_link) {
  ASSIGN_OR_RETURN(std::string target, syscalls::readlink(disk_link));
  ASSIGN_OR_RETURN(
      std::string stat,
      ReadFileToString(absl::StrCat(
          "/sys/block/", target.substr(target.rfind('/') + 1), "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(stat, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  uint64_t sectors = 0;
  if (fields.size() <= kSectorsReadField ||
      !absl::SimpleAtoi(fields[kSectorsReadField], &sectors)) {
    return absl::InternalError(absl::StrCat("no sectors in ", stat));
  }
  return sectors;
}

// Writes the dirty data of the pool and drops the kernel's caches, so that
// what the next reading of the disk's counter sees is what a request reads
// from the disk (the cache database is on the root disk, not the pool's).
absl::Status ColdCaches() {
  RETURN_IF_ERROR(Run({"/usr/bin/sync"}));
  return WriteStringToFile("/proc/sys/vm/drop_caches", "3");
}

// Reads every entry of the directory `dir` is open on, through that
// descriptor.
absl::Status ReadAllNames(const FileDescriptor &dir) {
  constexpr size_t kBufferBytes = 32768;
  std::vector<char> buffer(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n,
                     BackingGetdents64(dir, buffer.data(), buffer.size()));
    if (n == 0) return absl::OkStatus();
  }
}

// A warm cache after a reboot: listing the bulk directory and looking up a
// file in it reads nothing from the pool's disk, what answers is dcfs's
// database. The directory is held open across the cold caches and read through
// the descriptor, so that no lookup of its name in the root of
// the pool, which a recovery may have reset, is part of what is measured.
absl::Status WarmListingReadsNothing() {
  ASSIGN_OR_RETURN(FileDescriptor held,
                   BackingOpenat(DirFd::Cwd(), Join(kCached, kBulk),
                                 O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(ColdCaches());
  ASSIGN_OR_RETURN(uint64_t before, SectorsRead(kPoolDisk));
  RETURN_IF_ERROR(ReadAllNames(held));
  RETURN_IF_ERROR(BackingFstatat(held, "bulk-0001").status());
  ASSIGN_OR_RETURN(uint64_t after, SectorsRead(kPoolDisk));
  if (after != before) {
    return absl::InternalError(
        absl::StrCat("the pool's disk was read: ", after - before, " sectors"));
  }
  return absl::OkStatus();
}

// The positive control of the check above: the same listing of the bulk
// directory of the pool itself, with the caches cold, does read its disk, so
// a counter that cannot move is not taken for a warm cache.
absl::Status ColdListingReadsTheDisk() {
  RETURN_IF_ERROR(ColdCaches());
  ASSIGN_OR_RETURN(uint64_t before, SectorsRead(kPoolDisk));
  RETURN_IF_ERROR(ListDirectory(Join(kPool, kBulk)).status());
  ASSIGN_OR_RETURN(uint64_t after, SectorsRead(kPoolDisk));
  if (after == before) {
    return absl::InternalError("a cold listing of the pool read no sectors");
  }
  return absl::OkStatus();
}

// What a reader of `root` (dcfs's view, or the NFS mount of it) sees.
void CheckReader(Report &report, std::string_view who, std::string_view root) {
  auto name = [&](std::string_view check) {
    return absl::StrCat(who, "-", check);
  };
  report.Check(name("top-of-the-pool"),
               ListingIs(root, {"top.txt", "subvol", "media", "bulk"}, false));
  report.Check(name("bulk-directory"),
               ListingIs(Join(root, kBulk), {"bulk-0000", "bulk-0599"}, false));
  report.Check(name("top-file"), FileIs(Join(root, "top.txt"), "top"));
  report.Check(name("bound-subvolume-shows-its-contents"),
               ListingIs(Join(root, kSubvolume), {"inside"}, true));
  report.Check(
      name("bound-subvolume-file"),
      FileIs(Join(Join(root, kSubvolume), "inside"), "inside the subvolume"));
  report.Check(
      name("bound-submount-shows-its-contents"),
      ListingIs(Join(root, kMedia), {"ext4-file", "lost+found"}, true));
  report.Check(name("bound-submount-file"),
               FileIs(Join(Join(root, kMedia), "ext4-file"), "from the ext4"));
}

// The bound names cannot be removed or moved, as on the native filesystem.
void CheckBusy(Report &report, std::string_view root) {
  for (std::string_view bound : {kSubvolume, kMedia}) {
    std::string path = Join(root, bound);
    report.Check(absl::StrCat("busy-rmdir-", bound),
                 FailsWith(syscalls::rmdir(path), {EBUSY}, "rmdir"));
    report.Check(absl::StrCat("busy-rename-", bound),
                 FailsWith(syscalls::rename(path, Join(root, "moved")), {EBUSY},
                           "rename"));
  }
}

// What dcfs's journal says of the previous boot's end. Both are positive
// lines (an absent line is not a clean end): the clean reboot of boot 1 left
// "shutdown: clean" and this boot's start found it ("ended cleanly"); the
// power cut of boot 2 left neither, and this boot's start said so.
std::string YesNo(bool value) { return value ? "yes" : "no"; }

absl::Status PreviousEndWas(int boot) {
  ASSIGN_OR_RETURN(std::string now,
                   RunCapture({"/usr/bin/journalctl", "--no-pager", "-b", "0",
                               "-t", "dcfs", "-o", "cat"}));
  bool found_clean =
      absl::StrContains(now, "recovery: the last run ended cleanly");
  bool found_unclean = absl::StrContains(now, "did not shut down cleanly");
  if (boot == kCutBoot + 1) {
    if (!found_unclean || found_clean) {
      return absl::InternalError(absl::StrCat(
          "after the power cut dcfs found an unclean end: ",
          YesNo(found_unclean), ", a clean one: ", YesNo(found_clean)));
    }
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::string before,
                   RunCapture({"/usr/bin/journalctl", "--no-pager", "-b", "-1",
                               "-t", "dcfs", "-o", "cat"}));
  if (!found_clean || found_unclean ||
      !absl::StrContains(before, "shutdown: clean")) {
    return absl::InternalError(absl::StrCat(
        "after the clean reboot dcfs found a clean end: ", YesNo(found_clean),
        ", an unclean one: ", YesNo(found_unclean),
        ", the last boot logged a clean shutdown: ",
        YesNo(absl::StrContains(before, "shutdown: clean"))));
  }
  return absl::OkStatus();
}

// --- SnapRAID's mountpoints --------------------------------------------

// One SnapRAID 15.3 sync, natively in the pool's kSnapshots: a read-only
// snapshot of the pool as `scan` (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2,
// BTRFS_SUBVOL_RDONLY) and a file read from it; `stable` renamed to
// `stable.retiring`, `pending` to `stable`, `scan` to `pending`; and
// `stable.retiring` deleted (btrfs_ioctl_snap_destroy). What it deleted: the
// tree id of that subvolume, if there was one.
absl::StatusOr<uint64_t> TreeIdOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY));
  btrfs_ioctl_get_subvol_info_args info = {};
  RETURN_IF_ERROR(
      BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(root, &info).status());
  return info.treeid;
}

absl::StatusOr<std::optional<uint64_t>> SyncNatively() {
  std::string dir = Join(kPool, kSnapshots);
  auto in = [&](std::string_view name) { return Join(dir, name); };
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  {
    ASSIGN_OR_RETURN(
        FileDescriptor pool,
        BackingOpenat(DirFd::Cwd(), kPool, O_RDONLY | O_DIRECTORY));
    btrfs_ioctl_vol_args_v2 args = {};
    args.flags = BTRFS_SUBVOL_RDONLY;
    std::string_view("scan").copy(args.name, sizeof(args.name) - 1);
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(
                        at, {.args = args, .named = pool})
                        .status());
  }
  RETURN_IF_ERROR(FileIs(Join(in("scan"), "top.txt"), "top"));
  std::optional<uint64_t> deleted;
  if (BackingFstatat(DirFd::Cwd(), in("stable")).ok()) {
    RETURN_IF_ERROR(syscalls::rename(in("stable"), in("stable.retiring")));
    ASSIGN_OR_RETURN(deleted, TreeIdOf(in("stable.retiring")));
  }
  if (BackingFstatat(DirFd::Cwd(), in("pending")).ok()) {
    RETURN_IF_ERROR(syscalls::rename(in("pending"), in("stable")));
  }
  RETURN_IF_ERROR(syscalls::rename(in("scan"), in("pending")));
  if (deleted.has_value()) {
    btrfs_ioctl_vol_args args = {};
    std::string_view("stable.retiring").copy(args.name, sizeof(args.name) - 1);
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(at, &args).status());
  }
  return deleted;
}

// The deleted subvolume root process `pid` holds a descriptor on, if any,
// as dcfs's pin of a stub would (DirCacheFS::PinnedRootStat): a subvolume
// root is inode 256 (kernel_facts_btrfs_subvol_test:
// ASubvolumeRootIsInode256OnADeviceOfItsOwn), and a /proc/PID/fd link of a
// deleted one ends so (fs/d_path.c:d_path, Linux v6.18). A process or
// descriptor that ends during the walk is skipped (ENOENT).
absl::StatusOr<std::optional<std::string>> DeletedRootHeldBy(
    std::string_view pid) {
  std::string fds = absl::StrCat("/proc/", pid, "/fd");
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(fds);
  if (!names.ok() && StatusToErrno(names.status()) == ENOENT) {
    return std::nullopt;
  }
  RETURN_IF_ERROR(names.status());
  for (const std::string &fd : *names) {
    std::string link = Join(fds, fd);
    absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), link);
    if (!st.ok() && StatusToErrno(st.status()) == ENOENT) continue;
    RETURN_IF_ERROR(st.status());
    if (!S_ISDIR(st->st_mode) || st->st_ino != BTRFS_FIRST_FREE_OBJECTID) {
      continue;
    }
    absl::StatusOr<std::string> target = syscalls::readlink(link);
    if (!target.ok() && StatusToErrno(target.status()) == ENOENT) continue;
    RETURN_IF_ERROR(target.status());
    if (absl::EndsWith(*target, " (deleted)")) return *target;
  }
  return std::nullopt;
}

// No process holds a deleted subvolume's root (DeletedRootHeldBy).
absl::Status NoDeletedSubvolumeHeld() {
  ASSIGN_OR_RETURN(std::vector<std::string> pids, ListDirectory("/proc"));
  for (const std::string &pid : pids) {
    int number = 0;
    if (!absl::SimpleAtoi(pid, &number)) continue;
    ASSIGN_OR_RETURN(std::optional<std::string> held, DeletedRootHeldBy(pid));
    if (!held.has_value()) continue;
    ASSIGN_OR_RETURN(std::string comm,
                     ReadFileToString(absl::StrCat("/proc/", pid, "/comm")));
    return absl::InternalError(
        absl::StrCat("process ", pid, " (", absl::StripSuffix(comm, "\n"),
                     ") holds a deleted subvolume: ", *held));
  }
  return absl::OkStatus();
}

// Syncs until one deletes a snapshot (the third, from an empty kSnapshots;
// the first otherwise), then: nothing holds it, and btrfs frees it. `btrfs
// subvolume sync` returns once its cleaner has dropped the subvolume (it asks
// again each second until then; a held one would never be dropped, and the
// check before it says so first); `btrfs subvolume list -d` lists none left.
absl::Status ReplacedSnapshotIsFreed() {
  constexpr int kSyncsToTheFirstDelete = 3;
  std::optional<uint64_t> deleted;
  for (int sync = 0; sync < kSyncsToTheFirstDelete && !deleted.has_value();
       ++sync) {
    ASSIGN_OR_RETURN(deleted, SyncNatively());
  }
  if (!deleted.has_value()) return absl::InternalError("no sync deleted one");
  RETURN_IF_ERROR(NoDeletedSubvolumeHeld());
  RETURN_IF_ERROR(
      Run({"/usr/bin/btrfs", "filesystem", "sync", std::string(kPool)}));
  RETURN_IF_ERROR(Run({"/usr/bin/btrfs", "subvolume", "sync",
                       std::string(kPool), absl::StrCat(*deleted)}));
  ASSIGN_OR_RETURN(std::string pending,
                   RunCapture({"/usr/bin/btrfs", "subvolume", "list", "-d",
                               std::string(kPool)}));
  if (!pending.empty()) {
    return absl::InternalError(absl::StrCat("deleted, not cleaned: ", pending));
  }
  return absl::OkStatus();
}

// The lines of this boot's journal, of dcfs alone (`tag`) or of everything,
// at `priority` or more urgent.
absl::StatusOr<std::string> Journal(std::string_view tag,
                                    std::string_view priority) {
  std::vector<std::string> argv = {
      "/usr/bin/journalctl", "--no-pager", "-b", "0", "-o", "cat", "-p",
      std::string(priority)};
  if (!tag.empty()) {
    argv.emplace_back("-t");
    argv.emplace_back(tag);
  }
  return RunCapture(argv);
}

int64_t Occurrences(std::string_view text, std::string_view what) {
  int64_t n = 0;
  for (size_t at = text.find(what); at != std::string_view::npos;
       at = text.find(what, at + what.size())) {
    ++n;
  }
  return n;
}

// systemd checked each mountpoint bind's mount point before mounting it
// (src/core/mount.c's check that it is empty, an opendir and readdir
// through dcfs), and found it empty, as dcfs serves a mountpoint: none of
// its lines that the check failed or found the directory not empty.
absl::Status SystemdCheckQuiet() {
  ASSIGN_OR_RETURN(std::string journal, Journal("", "info"));
  for (std::string_view name : {kSnapshots, kIgnored}) {
    for (std::string_view line :
         {absl::StrCat("Failed to check directory ", Join(kCached, name)),
          absl::StrCat("Directory ", Join(kCached, name),
                       " to mount over is not empty")}) {
      if (absl::StrContains(journal, line)) {
        return absl::InternalError(absl::StrCat("systemd logged '", line, "'"));
      }
    }
  }
  return absl::OkStatus();
}

// dcfs logged each mountpoint's first request once in this run, at INFO
// (russ, 2026-12-18: "INFO, once per name per run"), nothing at WARNING or
// ERROR about them, and read nothing below them: no out-of-band change, no
// stub refused below or at them.
absl::Status DcfsQuietAboutMountpoints() {
  ASSIGN_OR_RETURN(std::string info, Journal("dcfs", "info"));
  ASSIGN_OR_RETURN(std::string warnings, Journal("dcfs", "warning"));
  for (std::string_view name : {kSnapshots, kIgnored}) {
    std::string line = absl::StrCat("reached mountpoint ", name,
                                    " before anything was mounted over it");
    if (int64_t n = Occurrences(info, line); n != 1) {
      return absl::InternalError(
          absl::StrCat("'", line, "' ", n, " times, not once"));
    }
    if (absl::StrContains(warnings, line)) {
      return absl::InternalError(
          absl::StrCat("'", line, "' at WARNING or above"));
    }
  }
  for (std::string_view never :
       {"out-of-band change", "boundary stub snapraid-ignore",
        "boundary stub stable", "boundary stub pending",
        "boundary stub scan"}) {
    if (absl::StrContains(info, never)) {
      return absl::InternalError(absl::StrCat("dcfs logged '", never, "'"));
    }
  }
  return absl::OkStatus();
}

// The mountpoint binds show the pool's own directories.
absl::Status MountpointBindsShowThePool() {
  ASSIGN_OR_RETURN(std::vector<std::string> raw,
                   ListDirectory(Join(kPool, kSnapshots)));
  RETURN_IF_ERROR(ListingIs(Join(kCached, kSnapshots), raw, true));
  return FileIs(Join(Join(kCached, kIgnored), "ignored"), "not in parity");
}

// What the mountpoints show after systemd made their binds.
void CheckMountpoints(Report &report, std::string_view when) {
  auto name = [&](std::string_view check) {
    return absl::StrCat(check, "-", when);
  };
  report.Check(name("mountpoint-binds-show-the-pool"),
               MountpointBindsShowThePool());
  report.Check(name("systemd-check-quiet"), SystemdCheckQuiet());
  report.Check(name("replaced-snapshot-freed"), ReplacedSnapshotIsFreed());
  report.Check(name("dcfs-quiet-about-mountpoints"),
               DcfsQuietAboutMountpoints());
}

// With the mountpoint binds' units stopped (their mounts missing): each
// name is an empty directory, and a change in it is refused with EROFS:
// SnapRAID's save of a content file there fails, not lands in dcfs's view.
absl::Status MissingBindsAreEmptyAndRefuseChanges() {
  for (std::string_view name : {kSnapshots, kIgnored}) {
    std::string at = Join(kCached, name);
    RETURN_IF_ERROR(ListingIs(at, {}, true));
    absl::Status saved = WriteStringToFile(Join(at, "snapraid.content"), "x");
    if (StatusToErrno(saved) != EROFS) {
      return absl::InternalError(
          absl::StrCat("a content file saved in ", at, ": ", saved.ToString()));
    }
  }
  return absl::OkStatus();
}

// `systemctl stop` of the mountpoint binds' units, what dcfs serves without
// them, and `systemctl start`: systemd checks their mount points again.
void RestartMountpointBinds(Report &report) {
  std::vector<std::string> units;
  for (std::string_view name : {kSnapshots, kIgnored}) {
    absl::StatusOr<std::string> unit = UnitOf(Join(kCached, name));
    if (!report.Check("mountpoint-unit-name", unit.status())) return;
    units.push_back(*unit);
  }
  for (std::string_view verb : {"stop", "start"}) {
    std::vector<std::string> argv = {"/usr/bin/systemctl", std::string(verb)};
    argv.insert(argv.end(), units.begin(), units.end());
    if (!report.Check(absl::StrCat("mountpoint-binds-", verb), Run(argv))) {
      return;
    }
    if (verb == "stop") {
      report.Check("missing-binds-are-empty-and-refuse-changes",
                   MissingBindsAreEmptyAndRefuseChanges());
    }
  }
  if (report.Check("mountpoint-binds-active-again", MountsAreActive())) {
    CheckMountpoints(report, "after-restarting-the-binds");
  }
}

// --- NFS ---------------------------------------------------------------

absl::Status StartNfs() {
  RETURN_IF_ERROR(Run(
      {"/usr/bin/mkdir", "-p", "/proc/fs/nfsd", "/var/lib/nfs/rpc_pipefs"}));
  // Mounted already is fine: a second mount of either is EBUSY.
  for (const auto &[source, target, type] :
       {std::array<std::string, 3>{"nfsd", "/proc/fs/nfsd", "nfsd"},
        {"sunrpc", "/var/lib/nfs/rpc_pipefs", "rpc_pipefs"}}) {
    absl::Status mounted =
        BackingMount(source.c_str(), target, type.c_str(), 0, nullptr);
    if (!mounted.ok() && StatusToErrno(mounted) != EBUSY) return mounted;
  }
  RETURN_IF_ERROR(Run({"/usr/bin/systemd-tmpfiles", "--create",
                       "/usr/lib/tmpfiles.d/rpcbind.conf"}));
  for (const auto &[unit, command] :
       std::vector<std::pair<std::string, std::vector<std::string>>>{
           {"dcfs-test-rpcbind", {"/usr/sbin/rpcbind", "-f", "-w"}}}) {
    std::vector<std::string> argv = {"/usr/bin/systemd-run", "--collect",
                                     absl::StrCat("--unit=", unit)};
    argv.insert(argv.end(), command.begin(), command.end());
    RETURN_IF_ERROR(Run(argv));
  }
  RETURN_IF_ERROR(StartNfsd({"/usr/sbin/rpc.nfsd"}, NfsVersion::kV4).status());
  RETURN_IF_ERROR(WriteStringToFile(
      kExportsFile,
      absl::StrCat(kCached, " 127.0.0.1(", kExportOptions, ")\n")));
  RETURN_IF_ERROR(Run({"/usr/sbin/exportfs", "-ra"}));
  // mountd in its forking mode, so that the unit is started when the parent
  // has exited, after the daemon has registered: the export's upcall has a
  // listener before the first mount.
  std::vector<std::string> mountd = {"/usr/bin/systemd-run",
                                     "--collect",
                                     "--unit=dcfs-test-mountd",
                                     "-p",
                                     "Type=forking",
                                     "/usr/sbin/rpc.mountd"};
  std::vector<std::string> flags = RpcMountdArgs(NfsVersion::kV4);
  flags.pop_back();  // --foreground
  mountd.insert(mountd.end(), flags.begin(), flags.end());
  RETURN_IF_ERROR(Run(mountd));
  std::vector<std::string> mount = {"/usr/bin/mount"};
  std::vector<std::string> args =
      NfsMountArgs(NfsVersion::kV4, absl::StrCat("127.0.0.1:", kCached), kNfs);
  mount.insert(mount.end(), args.begin(), args.end());
  return Run(mount);
}

// What a clean shutdown wants: nothing of nfsd holds the export of dcfs.
absl::Status StopNfs() {
  RETURN_IF_ERROR(Run({"/usr/bin/umount", std::string(kNfs)}));
  RETURN_IF_ERROR(Run({"/usr/sbin/exportfs", "-ua"}));
  RETURN_IF_ERROR(Run({"/usr/sbin/rpc.nfsd", "0"}));
  return Run(
      {"/usr/bin/systemctl", "stop", "dcfs-test-mountd", "dcfs-test-rpcbind"});
}

class Handle {
 public:
  file_handle &get() {
    return *reinterpret_cast<file_handle *>(buffer_.data());
  }
  std::string Bytes() {
    return {reinterpret_cast<const char *>(buffer_.data()),
            sizeof(file_handle) + get().handle_bytes};
  }
  absl::Status Load(std::string_view bytes) {
    if (bytes.size() > buffer_.size()) {
      return absl::InternalError("a saved handle that is too long");
    }
    std::memcpy(buffer_.data(), bytes.data(), bytes.size());
    return absl::OkStatus();
  }
  void Reset() { get().handle_bytes = kMaxHandleBytes; }

 private:
  alignas(file_handle)
      std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer_ =
          {};
};

std::string HandleFile(int boot) {
  return absl::StrCat(kStateDir, "/handle-", boot);
}

// The handle of the top file that dcfs gave before the reboot or the cut
// (name_to_handle_at on its mount: the NFS client has none, ENOTSUPP, and
// knfsd's file handle is made of this one) still opens it on the new mount.
absl::Status PreviousHandleStillOpens(int boot) {
  ASSIGN_OR_RETURN(std::string saved, ReadFileToString(HandleFile(boot - 1)));
  Handle handle;
  RETURN_IF_ERROR(handle.Load(saved));
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   BackingOpenat(DirFd::Cwd(), kCached, O_RDONLY));
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenByHandleAt(mount, handle.get(), O_RDONLY));
  std::array<char, kTopFileBytes> buffer = {};
  ASSIGN_OR_RETURN(size_t n, BackingRead(file, buffer.data(), buffer.size()));
  if (std::string_view(buffer.data(), n) != "top") {
    return absl::InternalError("the old handle opened another file");
  }
  return absl::OkStatus();
}

absl::Status SaveHandle(int boot) {
  Handle handle;
  handle.Reset();
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(DirFd::Cwd(), Join(kCached, "top.txt"),
                                        handle.get(), mount_id));
  return WriteDurably(HandleFile(boot), handle.Bytes());
}

// A write through the NFS client to the top of the pool is in dcfs's view and
// in the backing filesystem, made durable.
absl::Status WriteThroughNfs(int boot) {
  std::string name = absl::StrCat("written-boot", boot);
  std::string text = absl::StrCat("through nfs in boot ", boot);
  RETURN_IF_ERROR(WriteDurably(Join(kNfs, name), text));
  RETURN_IF_ERROR(FileIs(Join(kCached, name), text));
  return FileIs(Join(kPool, name), text);
}

// What earlier boots wrote and made durable is there.
absl::Status EarlierWritesAreThere(int boot) {
  for (int earlier = kFirstBoot; earlier < boot; ++earlier) {
    std::string name = absl::StrCat("written-boot", earlier);
    std::string text = absl::StrCat("through nfs in boot ", earlier);
    RETURN_IF_ERROR(FileIs(Join(kPool, name), text));
    RETURN_IF_ERROR(FileIs(Join(kCached, name), text));
    RETURN_IF_ERROR(FileIs(Join(kNfs, name), text));
  }
  return absl::OkStatus();
}

// The power cut: the guest's reboot (the last line of guest/systemd_run.sh
// runs `systemctl --no-block reboot`) becomes the machine's reset with no
// unmount and no sync: `reboot -f -n`, which is reboot(2) at once, where
// `--force --force` would sync first. `systemctl` of /usr/local/sbin, which
// comes first in the units' PATH, is this binary: run so (AsSystemctl), it
// forwards everything to the real one and turns a reboot into that. Before the
// cut, a write nothing syncs: whether it survives is printed, not judged
// (the kernel may write it back by its own clock, which a verdict cannot rest
// on).
absl::Status ArrangeThePowerCut() {
  RETURN_IF_ERROR(Run({"/usr/bin/mkdir", "-p", "/usr/local/sbin"}));
  RETURN_IF_ERROR(WriteStringToFile(Join(kPool, "unsynced"), "never synced"));
  return syscalls::symlink(kWrapperTarget, kWrapperPath);
}

// What the cut did to the unsynced write of boot 2.
void ReportUnsyncedWrite() {
  absl::StatusOr<std::string> text = ReadFileToString(Join(kPool, "unsynced"));
  absl::PrintF("NOTE the write nothing synced before the cut is %s\n",
               text.ok() ? "there" : "gone");
}

absl::Status RemoveThePowerCut() {
  absl::Status status = BackingUnlinkat(DirFd::Cwd(), kWrapperPath, 0);
  if (StatusToErrno(status) == ENOENT) return absl::OkStatus();
  return status;
}

// What the NFS client sees and does, and what the boots before it left.
void CheckNfsSide(Report &report, int boot) {
  if (boot > kFirstBoot) {
    report.Check("dcfs-handle-survives", PreviousHandleStillOpens(boot));
    report.Check("earlier-writes-survive", EarlierWritesAreThere(boot));
  }
  CheckReader(report, "nfs", kNfs);
  report.Check("nfs-write-is-seen-and-durable", WriteThroughNfs(boot));
  report.Check("dcfs-handle-saved", SaveHandle(boot));
  // The other boots end with the clean stop of their daemons; the cut
  // boot's end is the cut.
  if (boot != kCutBoot) report.Check("nfs-stops", StopNfs());
}

// Waits for the console to have written what the verdict printed: the reset
// that follows is at once, and guest/init has lost a verdict to it before.
absl::Status DrainConsole() {
  ASSIGN_OR_RETURN(
      FileDescriptor console,
      BackingOpenat(DirFd::Cwd(), "/dev/console", O_WRONLY | O_NOCTTY));
  // TCSBRK with an argument other than 0 is tcdrain(3).
  return BackingIoctl<TCSBRK>(console, 1).status();
}

int AsSystemctl(const std::vector<std::string> &given) {
  std::vector<std::string> args = {"systemctl"};
  bool reboot = false;
  for (size_t i = 1; i < given.size(); ++i) {
    reboot = reboot || given[i] == "reboot";
    args.push_back(given[i]);
  }
  if (reboot) {
    // A console that cannot be drained is said, and the cut is made anyway:
    // a guest that does not reset hangs until the runner's limit.
    absl::Status drained = DrainConsole();
    if (!drained.ok()) {
      absl::PrintF("systemctl wrapper: console not drained: %s\n",
                   drained.ToString());
    }
    args = {"reboot", "-f", "-n"};
  }
  absl::StatusOr<ProgramRun> run =
      RunProgram(kRealSystemctl, args, Capture::kNothing);
  return run.ok() && run->wait_status == 0 ? 0 : 1;
}

int Main() {
  Report report;
  absl::StatusOr<int> boot = BootNumber();
  if (!boot.ok()) {
    report.Check("boot-number", boot.status());
    return 1;
  }
  report.Check("remove-the-power-cut", RemoveThePowerCut());
  if (*boot == kFirstBoot) {
    report.Check("build-pool-and-fstab-mounts", Build());
  }
  if (!report.Check("fstab-mounts-are-active", MountsAreActive())) return 1;
  CheckMountpoints(report, "at-boot");
  RestartMountpointBinds(report);
  if (*boot > kFirstBoot) {
    report.Check("warm-listing-reads-nothing", WarmListingReadsNothing());
    report.Check("warm-listing-control-reads-the-disk",
                 ColdListingReadsTheDisk());
    report.Check("previous-end-as-expected", PreviousEndWas(*boot));
    if (*boot > kCutBoot) ReportUnsyncedWrite();
  }
  absl::Status nfs = StartNfs();
  report.Check("nfs-export-and-mount", nfs);
  CheckReader(report, "local", kCached);
  CheckBusy(report, kCached);
  if (nfs.ok()) CheckNfsSide(report, *boot);
  if (*boot == kCutBoot) {
    report.Check("power-cut-arranged", ArrangeThePowerCut());
  }
  if (report.failed()) {
    // The state a failure leaves, for whoever reads the log.
    report.Check("state-dumped",
                 Run({"/usr/bin/systemctl", "--no-pager", "--failed"}));
    report.Check("journal-dumped",
                 Run({"/usr/bin/journalctl", "--no-pager", "-b", "-n", "120"}));
  }
  return report.failed() ? 1 : 0;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::vector<std::string> args(argv, argv + argc);
  std::string_view name = args[0];
  if (name.substr(name.rfind('/') + 1) == "systemctl") {
    return dcfs::AsSystemctl(args);
  }
  return dcfs::Main();
}
