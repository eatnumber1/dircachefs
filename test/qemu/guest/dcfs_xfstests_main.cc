// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// xfstests' generic tests against dcfs: the program of the xfstests_* guests
// (test/qemu/xfstests.bzl), which guest/init starts in the xfstests image.
// guest/dcfs_xfstests_plan.h says which tests a guest runs. Nothing here has a
// time limit: the harness ends a guest that hangs, and the last test that
// `check` named is the one that hung.
#include <bits/time.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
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
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "test/qemu/cost_cpu_stat.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/guest/dcfs_xfstests_plan.h"
#include "test/qemu/guest/syslog_receiver.h"
#include "test/qemu/guest/xfstests.h"
#include "test/qemu/guest/xfstests_lists.h"

namespace dcfs {
namespace {

// The two disks have the backing file system. dcfs serves a directory, not a
// disk, so each disk is mounted here, and xfstests' "devices" are the
// directory fs of each: xfstests mounts them with `mount -t fuse.dcfs`, and
// finds and unmounts them by the source's name. (The directory cannot be the
// root of the disk's mount: `umount ROOT` would unmount the disk.) With
// xfstests_native=1 xfstests mounts the disks itself, without dcfs.
constexpr std::string_view kSuite = "/xfstests";
constexpr std::string_view kTestDisk = "/dev/vda";
constexpr std::string_view kScratchDisk = "/dev/vdb";
constexpr std::string_view kTestBacking = "/backing/test";
constexpr std::string_view kScratchBacking = "/backing/scratch";
constexpr std::string_view kHelper = "/sbin/mount.fuse.dcfs";

absl::Status Umount(std::string_view what) {
  return RunCommand({"/usr/local/bin/umount", std::string(what)});
}

// Makes an empty file system of the type `fstype` on `disk`, with the options
// the harness formats a disk with. A disk that something still holds is
// refused: a daemon that did not exit, or a mount left behind.
absl::Status MakeFileSystem(std::string_view fstype,
                            const std::vector<std::string> &options,
                            std::string_view disk) {
  std::vector<std::string> argv = {absl::StrCat("/sbin/mkfs.", fstype),
                                   fstype == "ext4" ? "-F" : "-f", "-q"};
  argv.insert(argv.end(), options.begin(), options.end());
  argv.emplace_back(disk);
  return RunCommand(argv);
}

XfstestsMount Disk(std::string_view source, std::string_view directory) {
  return {.source = std::string(source), .directory = std::string(directory)};
}

// Everybody may enter it, as the root of a file system that mkfs made.
absl::Status MakePublicDirectory(std::string_view path) {
  constexpr mode_t kMode = 0755;
  return syscalls::mkdir(path, kMode);
}

// Mounts `disk` at `directory`, with the directory fs that dcfs serves.
absl::Status MountBacking(std::string_view disk, std::string_view directory,
                          std::string_view fstype) {
  RETURN_IF_ERROR(BackingMount(std::string(disk).c_str(), directory,
                               std::string(fstype).c_str(), 0, nullptr));
  return MakePublicDirectory(absl::StrCat(directory, "/fs"));
}

// The type of the file system on `disk`.
absl::StatusOr<std::string> TypeOn(std::string_view disk) {
  ASSIGN_OR_RETURN(
      ProgramRun run,
      RunProgram("/sbin/blkid",
                 {{"blkid", "-o", "value", "-s", "TYPE", std::string(disk)}},
                 Capture::kStdout));
  std::string type(absl::StripSuffix(run.output, "\n"));
  if (type != "ext4" && type != "xfs" && type != "btrfs") {
    return FailedPreconditionErrorBuilder()
           << disk << " is '" << type << "', not ext4, xfs or btrfs";
  }
  return type;
}

// What the tests need of the guest beside their file systems.
absl::Status PrepareGuest() {
  constexpr mode_t kEveryUser = 0666;
  for (std::string_view node : {"null", "zero", "full", "random", "urandom"}) {
    RETURN_IF_ERROR(syscalls::chmod(absl::StrCat("/dev/", node), kEveryUser));
  }
  // bash's process substitution.
  for (std::string_view link :
       {"fd /proc/self/fd", "stdin /proc/self/fd/0", "stdout /proc/self/fd/1",
        "stderr /proc/self/fd/2"}) {
    std::pair<std::string_view, std::string_view> name_and_target =
        absl::StrSplit(link, ' ');
    absl::Status linked = syscalls::symlink(
        name_and_target.second, absl::StrCat("/dev/", name_and_target.first));
    if (!linked.ok() && !absl::IsAlreadyExists(linked)) return linked;
  }
  // dcfs commits to its cache durably: on the image's disk each commit would
  // wait for the host.
  RETURN_IF_ERROR(BackingMount("tmpfs", "/cache", "tmpfs", 0, "size=256m"));
  RETURN_IF_ERROR(BackingMount("tmpfs", "/tmp", "tmpfs", 0, "size=128m"));
  // umount.fuse.dcfs asks fusectl whether the daemon is done. Without it a
  // umount returns while the daemon still has its cache open, and the next
  // mount of the source finds the cache locked.
  return BackingMount("fusectl", "/sys/fs/fuse/connections", "fusectl", 0,
                      nullptr);
}

// Puts guest/xfstests_mount_wrapper.cc before the mount helper.
absl::Status WrapMountHelper() {
  RETURN_IF_ERROR(syscalls::rename(kHelper, absl::StrCat(kHelper, ".real")));
  return syscalls::symlink(absl::StrCat(kSuite, "/src/mount_fuse_dcfs"),
                           kHelper);
}

// What the guest has used up so far, as a cost since its start.
absl::StatusOr<XfstestsCost> UsedSoFar(const std::string &cgroup) {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(std::string cpu_stat,
                   ReadFileToString(absl::StrCat(cgroup, "/cpu.stat")));
  ASSIGN_OR_RETURN(CpuStat cpu, ParseCpuStat(cpu_stat));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram("/usr/local/bin/cost_report",
                              {{"cost_report", "counts", cgroup, "", ""}},
                              Capture::kStdout));
  XfstestsCost cost = {.seconds = now.tv_sec, .cpu_usec = cpu.usage_usec};
  std::vector<std::string_view> words =
      absl::StrSplit(run.output, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  bool numbers = words.size() == cost.disks.size();
  for (size_t i = 0; numbers && i < words.size(); ++i) {
    numbers = absl::SimpleAtoi(words[i], &cost.disks[i]);
  }
  if (!numbers) {
    return InternalErrorBuilder() << "cost_report printed: " << run.output;
  }
  return cost;
}

// What each test cost: from the end of the one before to its own.
class Costs {
 public:
  explicit Costs(std::string cgroup) : cgroup_(std::move(cgroup)) { Start(); }

  // What came since the last test is no test's.
  void Start() { before_ = UsedSoFar(cgroup_); }

  void End(std::string_view id) {
    absl::StatusOr<XfstestsCost> now = UsedSoFar(cgroup_);
    status_.Update(before_.status());
    status_.Update(now.status());
    if (status_.ok()) by_id_[id] = now->Since(*before_);
    before_ = std::move(now);
  }

  // Nothing for a test that `check` ended without a line of its own.
  XfstestsCost Of(std::string_view id) const {
    auto cost = by_id_.find(id);
    return cost == by_id_.end() ? XfstestsCost{} : cost->second;
  }

  // The first count that failed.
  const absl::Status &status() const { return status_; }

 private:
  std::string cgroup_;
  absl::StatusOr<XfstestsCost> before_;
  absl::btree_map<std::string, XfstestsCost, std::less<>> by_id_;
  absl::Status status_;
};

class Guest {
 public:
  Guest(std::string fstype, std::vector<std::string> mkfs_options, bool native)
      : fstype_(std::move(fstype)),
        mkfs_options_(std::move(mkfs_options)),
        native_(native) {}

  // Makes the guest ready for xfstests.
  absl::Status SetUp() {
    RETURN_IF_ERROR(PrepareGuest());
    if (native_) {
      // xfstests makes the scratch file system, and not the other.
      RETURN_IF_ERROR(MakeFileSystem(fstype_, mkfs_options_, kTestDisk));
    } else {
      RETURN_IF_ERROR(WrapMountHelper());
      for (std::string_view path :
           {std::string_view("/backing"), kTestBacking, kScratchBacking}) {
        RETURN_IF_ERROR(MakePublicDirectory(path));
      }
      RETURN_IF_ERROR(MountBacking(kTestDisk, kTestBacking, fstype_));
      RETURN_IF_ERROR(MountBacking(kScratchDisk, kScratchBacking, fstype_));
    }
    return WriteStringToFile(absl::StrCat(kSuite, "/local.config"),
                             XfstestsLocalConfig(Config()));
  }

  // A new scratch file system, and a new cache of it: xfstests only deletes
  // the files, as it cannot make a file system of a type it does not know.
  absl::Status NewScratch() {
    if (!native_) {
      RETURN_IF_ERROR(Umount(kScratchBacking));
      for (std::string_view suffix : {"", "-wal", "-shm", "-recorded"}) {
        RemoveAll(absl::StrCat("/cache/backing_scratch_fs.db", suffix));
      }
    }
    RETURN_IF_ERROR(MakeFileSystem(fstype_, mkfs_options_, kScratchDisk));
    return native_ ? absl::OkStatus()
                   : MountBacking(kScratchDisk, kScratchBacking, fstype_);
  }

  XfstestsSuite Suite(size_t batch) const {
    // xfstests reads MKFS_OPTIONS for the file systems it makes itself;
    // DCFS_BACKINGS is for guest/xfstests_mount_wrapper.cc.
    return {
        .directory = std::string(kSuite),
        .check = {"/usr/bin/env",
                  "PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
                  "HOME=/root",
                  absl::StrCat("MKFS_OPTIONS=",
                               absl::StrJoin(mkfs_options_, " ")),
                  absl::StrCat("DCFS_BACKINGS=", kTestBacking, "=", kTestDisk,
                               ",", kScratchBacking, "=", kScratchDisk),
                  "src/nsexec", "-i", "-z", "bash", "./check"},
        .scratch = "/mnt/scratch",
        .batch = batch};
  }

  // Ends dcfs and unmounts the disks, so that what it writes as it ends, its
  // counters and its coverage, is there.
  absl::Status TearDown() const {
    ASSIGN_OR_RETURN(std::string mounts,
                     ReadFileToString("/proc/self/mountinfo"));
    std::vector<std::string_view> mounted = {"/mnt/scratch", "/mnt/test"};
    if (!native_) {
      mounted.insert(mounted.end(), {kScratchBacking, kTestBacking});
    }
    absl::Status status = absl::OkStatus();
    for (std::string_view directory : mounted) {
      if (!absl::StrContains(mounts, absl::StrCat(" ", directory, " "))) {
        continue;
      }
      status.Update(Umount(directory));
    }
    return status;
  }

 private:
  XfstestsConfig Config() const {
    if (native_) {
      return {.type = fstype_,
              .test = Disk(kTestDisk, "/mnt/test"),
              .scratch = Disk(kScratchDisk, "/mnt/scratch")};
    }
    return {
        .type = "fuse.dcfs",
        .test = Disk(absl::StrCat(kTestBacking, "/fs"), "/mnt/test"),
        .scratch = Disk(absl::StrCat(kScratchBacking, "/fs"), "/mnt/scratch")};
  }

  std::string fstype_;
  std::vector<std::string> mkfs_options_;
  bool native_;
};

void PrintEndOfLog(std::span<const std::string> log) {
  // chosen: enough for the last mount and what was wrong with it.
  constexpr size_t kLines = 40;
  absl::PrintF("the last lines dcfs logged:\n");
  for (const std::string &message : log.last(std::min(kLines, log.size()))) {
    absl::PrintF("  syslog: %s\n", message);
  }
}

// Runs the tests of `plan` and prints a line for each. `counted` is how the
// counts of what they cost went.
absl::StatusOr<std::vector<XfstestsResult>> RunPlan(
    const DcfsXfstestsPlan &plan, Guest &guest, absl::Status &counted) {
  RETURN_IF_ERROR(guest.SetUp());
  ASSIGN_OR_RETURN(std::string cgroup,
                   EnvironmentValueOfThisProcess("COST_CGROUP"));
  Costs costs(std::move(cgroup));
  XfstestsSuite suite = guest.Suite(plan.batch);
  suite.ended = [&](std::string_view id) { costs.End(id); };
  std::vector<XfstestsResult> results;
  for (std::span<const std::string> batch : Batches(plan)) {
    ASSIGN_OR_RETURN(std::vector<XfstestsResult> some,
                     RunXfstests(suite, batch, [&] {
                       absl::Status made = guest.NewScratch();
                       costs.Start();
                       return made;
                     }));
    for (XfstestsResult &result : some) {
      absl::PrintF("%s\n", XfstestsCostLine(result, costs.Of(result.id)));
      results.push_back(std::move(result));
    }
  }
  counted = costs.status();
  return results;
}

absl::Status Run() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  ASSIGN_OR_RETURN(std::string cpuinfo, ReadFileToString("/proc/cpuinfo"));
  // arch/um/kernel/um_arch.c:show_cpuinfo.
  std::string_view kind =
      absl::StrContains(cpuinfo, "User Mode Linux") ? "uml" : "qemu";
  ASSIGN_OR_RETURN(std::string fstype, TypeOn(kTestDisk));
  ASSIGN_OR_RETURN(
      DcfsXfstestsPlan plan,
      PlanDcfsXfstests(cmdline, fstype, kind, [](std::string_view name) {
        return ReadFileToString(
            name == "group.list"
                ? absl::StrCat(kSuite, "/tests/generic/group.list")
                : absl::StrCat(kSuite, "/dcfs/", name));
      }));
  absl::PrintF("xfstests: %d tests on %s\n", plan.ids.size(), fstype);

  ASSIGN_OR_RETURN(std::unique_ptr<SyslogReceiver> syslog,
                   SyslogReceiver::Start("/dev/log"));
  Guest guest(fstype, plan.mkfs_options, plan.native);
  absl::Status ended = absl::OkStatus();
  absl::StatusOr<std::vector<XfstestsResult>> results =
      RunPlan(plan, guest, ended);
  ended.Update(guest.TearDown());
  absl::StatusOr<std::vector<std::string>> log = syslog->Finish();
  absl::Status verdict = DcfsXfstestsVerdict(plan, results, ended, log, kind);
  if (!verdict.ok() && log.ok()) PrintEndOfLog(*log);
  return verdict;
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this program
// does not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main() {
  absl::Status status = dcfs::Run();
  if (status.ok()) {
    absl::PrintF("TEST xfstests PASS\n");
    return EXIT_SUCCESS;
  }
  absl::PrintF("TEST xfstests FAIL (%s)\n", status.ToString());
  return EXIT_FAILURE;
}
