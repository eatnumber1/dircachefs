// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher of a test script (guest/init runs `nfs_backing run SCRIPT`)
// and, in a guest booted with dcfs_backing=nfs42 (qemu_test's "nfs" disk),
// its mount (`nfs_backing mount`, which the scripts call): `mount /dev/vdb
// /src` mounts, over loopback, an
// NFS 4.2 export of that disk made by the same guest's knfsd, through the real
// client and server. The script runs in the initramfs as in every guest; only
// the NFS tools run in the Debian tree (/newroot), which the client's mount
// is bound out of. The version is part of the value: nfs3 and nfs41 are not
// made yet, and never 4.0. Any other mount is busybox's.
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

constexpr std::string_view kBusybox = "/bin/busybox";
constexpr std::string_view kDebian = "/newroot";
constexpr std::string_view kExport = "/exp";      // in the Debian tree
constexpr std::string_view kClient = "/src_nfs";  // in the Debian tree
constexpr std::string_view kServer = "127.0.0.1";

std::string Outside(std::string_view in_debian) {
  return absl::StrCat(kDebian, in_debian);
}

// The value of dcfs_backing= on the kernel command line, or empty.
absl::StatusOr<std::string> BackingMode() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, "dcfs_backing=")) return std::string(word);
  }
  return std::string();
}

// The line of /proc/self/mountinfo whose mount point is `target`.
absl::StatusOr<std::string> MountLine(std::string_view target) {
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && fields[4] == target) return std::string(line);
  }
  return NotFoundErrorBuilder() << target << " is not in mountinfo";
}

bool IsMounted(std::string_view target) { return MountLine(target).ok(); }

// busybox's mount and umount, which this program stands in front of.
absl::Status Busybox(std::vector<std::string> args) {
  args.insert(args.begin(), std::string(kBusybox));
  return RunCommand(args);
}

// A program of the Debian tree.
std::vector<std::string> InDebian(std::vector<std::string> argv) {
  argv.insert(argv.begin(), {"/bin/chroot", std::string(kDebian)});
  return argv;
}

absl::Status RunInDebian(std::vector<std::string> argv) {
  return RunCommand(InDebian(std::move(argv)));
}

// Starts `argv` as a daemon that stays in the foreground, in a session of its
// own with its output in `log`, and returns at once. It outlives this program.
absl::Status Daemon(std::vector<std::string> argv, std::string_view log) {
  ASSIGN_OR_RETURN(FileDescriptor out,
                   syscalls::open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid != 0) return absl::OkStatus();
  syscalls::setsid().IgnoreError();
  syscalls::dup2(out, STDOUT_FILENO).IgnoreError();
  syscalls::dup2(out, STDERR_FILENO).IgnoreError();
  syscalls::execv(argv[0], argv).IgnoreError();
  syscalls::_exit(127);
}

// The guest's server: the disk, nfsd, mountd, idmapd and rpcbind.
absl::Status StartServer(std::string_view device) {
  RETURN_IF_ERROR(
      RunCommand({"/bin/mkdir", "-p", Outside(kExport), Outside(kClient),
                  Outside("/var/lib/nfs/rpc_pipefs"), "/proc/fs/nfsd"}));
  RETURN_IF_ERROR(
      Busybox({"mount", "-t", "ext4", std::string(device), Outside(kExport)}));
  // What nothing else in the guest sets up (no systemd): the nfsd file system
  // that rpc.nfsd and exportfs talk to the kernel through (also here, to end
  // the grace period), and rpc_pipefs, through which the kernel's upcalls
  // reach mountd and idmapd (guest/nfs.sh says what each lacking does).
  RETURN_IF_ERROR(Busybox({"mount", "-t", "nfsd", "nfsd", "/proc/fs/nfsd"}));
  RETURN_IF_ERROR(RunInDebian(
      {"/usr/bin/mkdir", "-p", "/proc/fs/nfsd", "/var/lib/nfs/rpc_pipefs"}));
  RETURN_IF_ERROR(
      RunInDebian({"/usr/bin/mount", "-t", "nfsd", "nfsd", "/proc/fs/nfsd"}));
  RETURN_IF_ERROR(RunInDebian({"/usr/bin/mount", "-t", "rpc_pipefs", "sunrpc",
                               "/var/lib/nfs/rpc_pipefs"}));
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/rpcbind"}));
  RETURN_IF_ERROR(
      Daemon(InDebian({"/usr/sbin/rpc.idmapd", "-f"}), "/tmp/idmapd.log"));
  RETURN_IF_ERROR(
      StartNfsd(InDebian({"/usr/sbin/rpc.nfsd"}), NfsVersion::kV4).status());
  // A server that starts for the first time has no client to wait for: end
  // its grace period now that nfsd is up (write_v4_end_grace, fs/nfsd/
  // nfsctl.c, Linux 6.12, 6.18 and 7.3: EBUSY while nfsd is not up).
  RETURN_IF_ERROR(WriteFile("/proc/fs/nfsd/v4_end_grace", "Y\n"));
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/exportfs", "-o",
                               "rw,fsid=1,no_subtree_check,no_root_squash",
                               absl::StrCat(kServer, ":", kExport)}));
  return Daemon(InDebian({"/usr/sbin/rpc.mountd", "--no-nfs-version", "3",
                          "--nfs-version", "4", "--foreground"}),
                "/tmp/mountd.log");
}

absl::Status MountBacking(std::string_view device, std::string_view target) {
  if (!IsMounted(Outside(kExport))) RETURN_IF_ERROR(StartServer(device));
  RETURN_IF_ERROR(RunCommand({"/bin/mkdir", "-p", std::string(target)}));
  // The client is mounted in the Debian tree, by its mount.nfs4, and the
  // mount bound to where the script wants it.
  if (!IsMounted(Outside(kClient))) {
    std::vector<std::string> args = NfsMountArgs(
        NfsClientVersion::kV42, absl::StrCat(kServer, ":", kExport), kClient);
    args.insert(args.begin(), "/usr/bin/mount");
    RETURN_IF_ERROR(RunInDebian(args));
  }
  RETURN_IF_ERROR(
      Busybox({"mount", "--bind", Outside(kClient), std::string(target)}));
  // The proof a test's log carries: the backing is NFS, at this version.
  ASSIGN_OR_RETURN(std::string line, MountLine(Outside(kClient)));
  std::cout << "NFS-BACKING " << target << ": " << line << "\n";
  RET_CHECK(absl::StrContains(line, " nfs4 ")) << line;
  RET_CHECK(absl::StrContains(line, "vers=4.2")) << line;
  return absl::OkStatus();
}

// The export's source device, from the mount table.
absl::StatusOr<std::string> ExportDevice() {
  ASSIGN_OR_RETURN(std::string line, MountLine(Outside(kExport)));
  std::vector<std::string_view> halves = absl::StrSplit(line, " - ");
  RET_CHECK_EQ(halves.size(), 2u) << line;
  std::vector<std::string_view> tail = absl::StrSplit(halves[1], ' ');
  RET_CHECK_GT(tail.size(), 1u) << line;
  return std::string(tail[1]);
}

// syncfs of the exported disk, with no descriptor of it left open (umount
// would find the disk busy).
absl::Status SyncExport() {
  ASSIGN_OR_RETURN(FileDescriptor exported,
                   syscalls::open(Outside(kExport), O_RDONLY | O_DIRECTORY));
  return syscalls::syncfs(exported);
}

// Ends the server in the order the design gives: the client's mounts first,
// a sync of the exported disk before nfsd stops, then the export removed,
// nfsd stopped and the disk read-only, unmounted and checked.
absl::Status Stop() {
  if (!IsMounted(Outside(kExport))) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string device, ExportDevice());
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && absl::StrContains(line, " nfs4 127.0.0.1:/exp ")) {
      RETURN_IF_ERROR(Busybox({"umount", std::string(fields[4])}));
    }
  }
  RETURN_IF_ERROR(SyncExport());
  std::cout << "NFS-STOP: 1 client unmounted, 2 syncfs of the export\n";
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/exportfs", "-ua"}));
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/rpc.nfsd", "0"}));
  // pkill exits 1 for a daemon that is not there, which nothing minds.
  RunInDebian({"/usr/bin/pkill", "-x", "rpc.mountd"}).IgnoreError();
  RunInDebian({"/usr/bin/pkill", "-x", "rpc.idmapd"}).IgnoreError();
  std::cout << "NFS-STOP: 3 exportfs -ua, 4 nfsd 0, 5 mountd and idmapd gone\n";
  RETURN_IF_ERROR(Busybox({"mount", "-o", "remount,ro", Outside(kExport)}));
  RETURN_IF_ERROR(Busybox({"umount", Outside(kExport)}));
  std::cout << "NFS-STOP: 6 remount ro, 7 umount\n";
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/dumpe2fs", "-h", device}));
  return RunInDebian({"/usr/sbin/e2fsck", "-fn", device});
}

// Runs the test script as guest/init did: in the Debian tree (a guest with a
// rootfs and no NFS backing), or here, with its status as this program's;
// then in an NFS guest the stop.
int RunScript(const std::string &mode, const std::string &script) {
  std::vector<std::string> argv = {"/bin/sh", script};
  if (mode.empty()) {
    argv = InDebian({"/bin/sh", script});
  }
  absl::StatusOr<ProgramRun> run = RunProgram(argv[0], argv, Capture::kNothing);
  if (!run.ok()) {
    std::cerr << "nfs_backing: " << run.status() << "\n";
    return 1;
  }
  int code = WIFEXITED(run->wait_status) ? WEXITSTATUS(run->wait_status) : 1;
  if (!mode.empty()) {
    if (absl::Status s = Stop(); !s.ok()) {
      std::cerr << "nfs_backing: stop: " << s << "\n";
      return 1;
    }
  }
  return code;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  // mount(8)'s own options are not this program's flags: ParseCommandLine
  // keeps every argument it does not know, in order.
  const std::vector<char *> parsed = absl::ParseCommandLine(argc, argv);
  std::vector<std::string> args(parsed.begin(), parsed.end());
  absl::StatusOr<std::string> mode = dcfs::BackingMode();
  if (!mode.ok()) {
    std::cerr << "nfs_backing: " << mode.status() << "\n";
    return 1;
  }
  if (args.size() == 3 && args[1] == "run") {
    return dcfs::RunScript(*mode, args[2]);
  }
  // `nfs_backing mount ARGS`: what the scripts call for `mount /dev/vdb DIR`.
  // mount-long-commit is testutil's: ext4 with a commit interval that never
  // fires, which an NFS backing has no use for.
  if (args.size() < 2 ||
      (args[1] != "mount" && args[1] != "mount-long-commit")) {
    std::cerr << "usage: nfs_backing run SCRIPT | mount[-long-commit] ARGS\n";
    return 2;
  }
  absl::Status status;
  if (*mode == "nfs42" && args.size() == 4 &&
      absl::StartsWith(args[2], "/dev/vd") && absl::StartsWith(args[3], "/")) {
    status = dcfs::MountBacking(args[2], args[3]);
  } else {
    // Every other mount is busybox's, or testutil's.
    std::vector<std::string> real =
        args[1] == "mount"
            ? std::vector<std::string>{std::string(dcfs::kBusybox), "mount"}
            : std::vector<std::string>{"/bin/testutil", "mount-long-commit"};
    real.insert(real.end(), args.begin() + 2, args.end());
    status = dcfs::syscalls::execv(real[0], real);
  }
  if (!status.ok()) {
    std::cerr << "nfs_backing: " << status << "\n";
    return 1;
  }
  return 0;
}
