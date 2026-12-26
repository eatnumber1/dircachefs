// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher of a test script (guest/init runs `nfs_backing run SCRIPT`)
// and, in a guest booted with dcfs_backing=nfs42 (qemu_test's "nfs" disk),
// its mount (`nfs_backing mount`, which the scripts call): `mount /dev/vdb
// /src` mounts, over loopback, an NFS 4.2 export of that disk made by the same
// guest's knfsd, through the real client and server (guest/nfs_backing.h). The
// script runs in the initramfs as in every guest. The version is part of the
// value: nfs3 and nfs41 are not made yet, and never 4.0.
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/ret_check.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/nfs_backing.h"

namespace dcfs {
namespace {

constexpr std::string_view kBusybox = "/bin/busybox";
constexpr std::string_view kNfsMode = "nfs42";
// `nfs_backing run SCRIPT`, and `nfs_backing mount DEV DIR` (argv[0] counts).
constexpr size_t kRunArgs = 3;
constexpr size_t kMountArgs = 4;
// The words of argv after the program's name: the command, its arguments.
constexpr size_t kFirstArg = 2;
constexpr int kUsageStatus = 2;
// Of a block device's stat (Documentation/block/stat.rst): the third.
constexpr size_t kSectorsReadField = 2;

int RunScript(const std::string &mode, const std::string &script) {
  std::vector<std::string> argv = {"/bin/sh", script};
  if (mode.empty()) {
    argv = {"/bin/chroot", "/newroot", "/bin/sh", script};
  }
  absl::StatusOr<ProgramRun> run = RunProgram(argv[0], argv, Capture::kNothing);
  if (!run.ok()) {
    absl::FPrintF(stderr, "nfs_backing: %s\n", run.status().ToString());
    return 1;
  }
  int code = WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : 1;
  if (!mode.empty()) {
    absl::Status stop = StopNfsBacking(true);
    if (!stop.ok()) {
      absl::FPrintF(stderr, "nfs_backing: stop: %s\n", stop.ToString());
      return 1;
    }
  }
  return code;
}

// `nfs_backing mount ARGS`: what the scripts call for `mount /dev/vdb DIR`.
// mount-long-commit is testutil's: ext4 with a commit interval that never
// fires, which an NFS backing has no use for. On NFS the one mount of a disk
// is the NFS client's; every other mount is busybox's, or testutil's.
absl::Status Mount(const std::string &mode,
                   const std::vector<std::string> &args) {
  if (mode == kNfsMode && args.size() == kMountArgs &&
      absl::StartsWith(args[kFirstArg], "/dev/vd") &&
      absl::StartsWith(args[kFirstArg + 1], "/")) {
    return MountNfsBacking({.device = args[kFirstArg], .directory = ""},
                           args[kFirstArg + 1]);
  }
  std::vector<std::string> real =
      args[1] == "mount"
          ? std::vector<std::string>{std::string(kBusybox), "mount"}
          : std::vector<std::string>{"/bin/testutil", "mount-long-commit"};
  real.insert(real.end(), args.begin() + kFirstArg, args.end());
  return syscalls::execv(real[0], real);
}

// `nfs_backing sectors-read DEV`: the sectors read of DEV, a path or a name
// under /dev, found by the node's number (guest/lib.sh, block_sysfs). On NFS
// the disk is the server's, which reads it when its cache or the client's asks,
// also some time after a drop of the caches: a count says nothing of dcfs, and
// is 0. What dcfs asks of a server spinup_ratchet_nfs_test counts.
absl::Status SectorsRead(std::string_view mode, std::string_view device) {
  if (mode == kNfsMode) {
    absl::PrintF("0\n");
    return absl::OkStatus();
  }
  std::string node = absl::StartsWith(device, "/")
                         ? std::string(device)
                         : absl::StrCat("/dev/", device);
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(node),
                   _ << "no block statistics for " << device);
  ASSIGN_OR_RETURN(
      std::string counters,
      ReadFileToString(absl::StrFormat("/sys/dev/block/%u:%u/stat",
                                       major(st.st_rdev), minor(st.st_rdev))),
      _ << "no block statistics for " << device);
  std::vector<std::string_view> fields =
      absl::StrSplit(counters, ' ', absl::SkipEmpty());
  RET_CHECK_GT(fields.size(), kSectorsReadField) << counters;
  absl::PrintF("%s\n", fields[kSectorsReadField]);
  return absl::OkStatus();
}

// `nfs_backing fsx-disables`: the features that fsx turns off through dcfs, in
// order, as it says them: when a feature's first use fails with an error that
// says "not here". On ext4, xfs and btrfs alike that is what dcfs lacks; on an
// NFS mount fsx turns two more off without dcfs too, one of them on 6.12 only.
absl::Status PrintFsxDisables(std::string_view mode) {
  std::vector<std::string_view> modes = {"COLLAPSE_RANGE", "INSERT_RANGE",
                                         "UNSHARE_RANGE", "WRITE_ZEROES"};
  if (mode == kNfsMode) {
    modes.emplace_back("KEEP_SIZE");
    ASSIGN_OR_RETURN(struct utsname kernel, syscalls::uname());
    if (absl::StartsWith(kernel.release, "6.12.")) {
      modes.emplace_back("ZERO_RANGE");
    }
  }
  absl::c_sort(modes);
  absl::PrintF("atomic writes need O_DIRECT (-Z)\n");
  for (std::string_view what :
       {"clone range", "dedupe range", "dontcache IO", "exchange range"}) {
    absl::PrintF("filesystem does not support %s\n", what);
  }
  for (std::string_view what : modes) {
    absl::PrintF("filesystem does not support fallocate mode FALLOC_FL_%s\n",
                 what);
  }
  return absl::OkStatus();
}

// The commands but `run`; nullopt if `args` is none.
std::optional<absl::Status> Command(const std::string &mode,
                                    const std::vector<std::string> &args) {
  if (args.size() == kRunArgs && args[1] == "sectors-read") {
    return SectorsRead(mode, args[kFirstArg]);
  }
  if (args.size() == kFirstArg && args[1] == "fsx-disables") {
    return PrintFsxDisables(mode);
  }
  if (args.size() < kFirstArg ||
      (args[1] != "mount" && args[1] != "mount-long-commit")) {
    return std::nullopt;
  }
  return Mount(mode, args);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // mount(8)'s own options are not this program's flags: ParseCommandLine
  // keeps every argument it does not know, in order.
  std::vector<std::string> args;
  for (std::string_view arg : absl::ParseCommandLine(argc, argv)) {
    args.emplace_back(arg);
  }
  absl::StatusOr<std::string> mode = dcfs::BackingMode();
  if (!mode.ok()) {
    absl::FPrintF(stderr, "nfs_backing: %s\n", mode.status().ToString());
    return 1;
  }
  if (args.size() == dcfs::kRunArgs && args[1] == "run") {
    return dcfs::RunScript(*mode, args[dcfs::kFirstArg]);
  }
  std::optional<absl::Status> status = dcfs::Command(*mode, args);
  if (!status.has_value()) {
    absl::FPrintF(stderr,
                  "usage: nfs_backing run SCRIPT | mount[-long-commit] ARGS | "
                  "sectors-read DEV | fsx-disables\n");
    return dcfs::kUsageStatus;
  }
  if (!status->ok()) {
    // As a failed check of a script, which run-qemu.sh looks for.
    absl::FPrintF(stderr, "TEST nfs-backing-%s FAIL (%s)\n", args[1],
                  status->ToString());
    return 1;
  }
  return 0;
}
