// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The xfstests guest's /sbin/mount.fuse.dcfs (guest/dcfs_xfstests_main.cc puts
// it over the real one, which it renames mount.fuse.dcfs.real). mount(8) runs
// it for every `mount -t fuse.dcfs` xfstests makes. Before it becomes the real
// helper (the same arguments, argv[0] kept: dcfs dispatches on it), it
//
// 1. joins the cgroup the guest counts a test's CPU time in ($COST_CGROUP,
//    guest/cost_lib.sh), so that the daemon it starts is counted there too;
// 2. unmounts the native filesystem the dcfs source lives on and mounts its
//    device there again, as the administrator does after a FS_IOC_SHUTDOWN
//    (row F1442; docs/design.md, "A crashed backing filesystem"): xfstests'
//    shutdown cases stop the filesystem through dcfs and then cycle-mount
//    it, which natively unmounts and mounts the device and so recovers it.
//    Every mount does it, stopped or not, as a native cycle mount does; the
//    new mount gets the timestamp options the test asked for
//    (/usr/local/bin/mount passes them; a stopped filesystem refuses the
//    `mount -o remount` that set them before). A remount of dcfs itself
//    (-o remount) leaves the backing alone: dcfs is running over it, and so
//    does a mount of a source a running daemon serves (generic/732 mounts
//    the scratch device a second time, sharing its superblock natively; the
//    real helper then refuses a second daemon on one cache database). A
//    superblock left after the unmount is refused. xfstests_mount_options.h
//    reads the arguments, $DCFS_BACKINGS and /proc/self/mountinfo, and
//    judges the unmount and the claim.

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/guest/xfstests_mount_options.h"

namespace dcfs {
namespace {

constexpr std::string_view kRealHelper = "/sbin/mount.fuse.dcfs.real";
// mount(8) calls a helper as `helper SOURCE MOUNTPOINT [-o OPTIONS]`.
constexpr size_t kHelperArgsAtLeast = 3;

// Unmounts the backing filesystem of `source` and mounts its device there
// again, with its type and the timestamp options of $DCFS_XFSTESTS_TIMES.
absl::Status RemountBacking(std::string_view source) {
  ASSIGN_OR_RETURN(std::string backings,
                   EnvironmentValueOfThisProcess("DCFS_BACKINGS"));
  ASSIGN_OR_RETURN(Backing backing, BackingOf(backings, source));
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  ASSIGN_OR_RETURN(std::string fstype, MountedType(mountinfo, backing.dir));
  ASSIGN_OR_RETURN(std::string times,
                   EnvironmentValueOfThisProcess("DCFS_XFSTESTS_TIMES"));
  ASSIGN_OR_RETURN(uint64_t flags, TimeFlags(times));
  ASSIGN_OR_RETURN(bool unmounted,
                   UnmountVerdict(BackingUmount2(backing.dir, 0),
                                  DcfsMountListed(mountinfo, source), backing));
  if (!unmounted) {
    absl::FPrintF(stderr,
                  "mount.fuse.dcfs (xfstests_mount_wrapper): left %s alone: "
                  "busy, and a fuse.dcfs mount of %s is listed\n",
                  backing.dir, source);
    return absl::OkStatus();
  }
  // The unmount ended the mount; a superblock held another way (a detached
  // clone or a mount elsewhere) would outlive it, and the mount below would
  // reuse it (fs/super.c:sget_fc). A mounted superblock claims its device
  // (block/bdev.c:bdev_open with a holder: ext4's and xfs's
  // setup_bdev_super, btrfs's btrfs_get_tree_super; Linux v6.12 and
  // v7.3-rc7) and an O_EXCL open claims it too (block/fops.c:blkdev_open),
  // so the open fails with EBUSY while one is left. Its descriptor closes at
  // once: the mount must claim the device itself.
  absl::Status claim =
      BackingOpenat(DirFd::kCwd, backing.device, O_RDONLY | O_EXCL | O_CLOEXEC)
          .status();
  // Mounted again whatever the verdict, so that a refused mount leaves the
  // backing in place for the tests after it.
  absl::Status mounted = BackingMount(backing.device.c_str(), backing.dir,
                                      fstype.c_str(), flags, nullptr);
  return RemountVerdict(claim, mounted, backing);
}

absl::Status Run(const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(std::string cgroup,
                   EnvironmentValueOfThisProcess("COST_CGROUP"));
  ASSIGN_OR_RETURN(std::string procs, CgroupProcsPath(cgroup));
  RETURN_IF_ERROR(WriteStringToFile(procs, absl::StrCat(syscalls::getpid())));
  if (args.size() >= kHelperArgsAtLeast && !IsRemount(args)) {
    RETURN_IF_ERROR(RemountBacking(args[1]));
  }
  return syscalls::execv(kRealHelper, args);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  absl::Status status = dcfs::Run(args);
  absl::FPrintF(stderr, "mount.fuse.dcfs (xfstests_mount_wrapper): %v\n",
                status);
  return 1;
}
