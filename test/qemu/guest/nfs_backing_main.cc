// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher of a test script (guest/init runs `nfs_backing run SCRIPT`)
// and, in a guest booted with dcfs_backing=nfs42 (qemu_test's "nfs" disk),
// its mount (`nfs_backing mount`, which the scripts call): `mount /dev/vdb
// /src` mounts, over loopback, an NFS 4.2 export of that disk made by the same
// guest's knfsd, through the real client and server (guest/nfs_backing.h). The
// script runs in the initramfs as in every guest. The version is part of the
// value: nfs3 and nfs41 are not made yet, and never 4.0.
#include <sys/wait.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls_process.h"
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
  if (args.size() < dcfs::kFirstArg ||
      (args[1] != "mount" && args[1] != "mount-long-commit")) {
    absl::FPrintF(stderr,
                  "usage: nfs_backing run SCRIPT | mount[-long-commit] ARGS\n");
    return dcfs::kUsageStatus;
  }
  absl::Status status = dcfs::Mount(*mode, args);
  if (!status.ok()) {
    absl::FPrintF(stderr, "nfs_backing: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
