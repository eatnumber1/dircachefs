// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's test launcher and, in a guest booted with dcfs_backing=nfs42
// (qemu_test_matrix's "nfs"), its /usr/sbin/mount: a script's `mount /dev/vdb
// /src` mounts, over loopback, an NFS 4.2 export of that disk made by the same
// guest's knfsd, through the real client and server. Any other call is the
// real mount(8)'s. The first call makes the server (disk at /exp, nfsd,
// mountd, rpcbind); `run SCRIPT` runs the script in the Debian tree, then
// syncs the export before nfsd stops. The version is part of the value: nfs3
// and nfs41 are not made yet, and never 4.0.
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
#include "bedrock/fd.h"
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

constexpr std::string_view kRealMount = "/usr/bin/mount";
constexpr std::string_view kExport = "/exp";
constexpr std::string_view kServer = "127.0.0.1";

// The value of dcfs_backing= on the kernel command line, or empty.
absl::StatusOr<std::string> BackingMode() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, "dcfs_backing=")) return std::string(word);
  }
  return std::string();
}

absl::StatusOr<bool> IsMounted(std::string_view target) {
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && fields[4] == target) return true;
  }
  return false;
}

// Starts `argv` as a daemon that stays in the foreground, in a session of its
// own with its output in `log`, and returns at once. It outlives this program,
// whose parent init takes it over.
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

absl::Status Mount(std::vector<std::string> args) {
  args.insert(args.begin(), std::string(kRealMount));
  return RunCommand(args);
}

// The guest's server: the disk, nfsd, mountd and rpcbind. Each of the three
// daemons forks into the background and returns; the script that follows
// finds it running.
absl::Status StartServer(std::string_view device) {
  RETURN_IF_ERROR(Mkdir(kExport));
  RETURN_IF_ERROR(
      Mount({"-t", "ext4", std::string(device), std::string(kExport)}));
  // What nothing else in the guest sets up (no systemd): the nfsd file system
  // that rpc.nfsd and exportfs talk to the kernel through, and rpc_pipefs,
  // through which the kernel's upcalls reach mountd and idmapd (guest/nfs.sh
  // says what each lacking does).
  RETURN_IF_ERROR(RunCommand(
      {"/usr/bin/mkdir", "-p", "/proc/fs/nfsd", "/var/lib/nfs/rpc_pipefs"}));
  RETURN_IF_ERROR(Mount({"-t", "nfsd", "nfsd", "/proc/fs/nfsd"}));
  RETURN_IF_ERROR(
      Mount({"-t", "rpc_pipefs", "sunrpc", "/var/lib/nfs/rpc_pipefs"}));
  RETURN_IF_ERROR(RunCommand({"/usr/sbin/rpcbind"}));
  RETURN_IF_ERROR(Daemon({"/usr/sbin/rpc.idmapd", "-f"}, "/tmp/idmapd.log"));
  absl::StatusOr<std::string> started =
      StartNfsd({"/usr/sbin/rpc.nfsd"}, NfsVersion::kV4);
  RETURN_IF_ERROR(started.status());
  // A server that starts for the first time has no client to wait for: end
  // its grace period now that nfsd is up (write_v4_end_grace, fs/nfsd/
  // nfsctl.c, Linux 6.12 and 6.18 and 7.3: EBUSY while nfsd is not up).
  RETURN_IF_ERROR(WriteFile("/proc/fs/nfsd/v4_end_grace", "Y\n"));
  RETURN_IF_ERROR(RunCommand({"/usr/sbin/exportfs", "-o",
                              "rw,fsid=1,no_subtree_check,no_root_squash",
                              absl::StrCat(kServer, ":", kExport)}));
  return Daemon({"/usr/sbin/rpc.mountd", "--no-nfs-version", "3",
                 "--nfs-version", "4", "--foreground"},
                "/tmp/mountd.log");
}

// The line of /proc/self/mountinfo of `target`, with its options.
absl::StatusOr<std::string> MountLine(std::string_view target) {
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && fields[4] == target) return std::string(line);
  }
  return NotFoundErrorBuilder() << target << " is not in mountinfo";
}

absl::Status MountBacking(std::string_view device, std::string_view target) {
  ASSIGN_OR_RETURN(bool served, IsMounted(kExport));
  if (!served) RETURN_IF_ERROR(StartServer(device));
  // The initramfs the other guests' scripts run in has the directory; the
  // Debian tree this guest's scripts run in has not.
  RETURN_IF_ERROR(RunCommand({"/usr/bin/mkdir", "-p", std::string(target)}));
  RETURN_IF_ERROR(RunCommand([&] {
    std::vector<std::string> args = NfsMountArgs(
        NfsClientVersion::kV42, absl::StrCat(kServer, ":", kExport), target);
    args.insert(args.begin(), std::string(kRealMount));
    return args;
  }()));
  // The proof a test's log carries: the backing is NFS, at this version.
  ASSIGN_OR_RETURN(std::string line, MountLine(target));
  std::cout << "NFS-BACKING " << target << ": " << line << "\n";
  RET_CHECK(absl::StrContains(line, " nfs4 ")) << line;
  RET_CHECK(absl::StrContains(line, "vers=4.2")) << line;
  return absl::OkStatus();
}

// The names the scripts use in /bin, which the Debian tree has in /usr/bin,
// and this program as the mount before the real one in PATH.
absl::Status LinkTools() {
  for (std::string_view tool : {"dcfs", "fhtest", "testutil", "kernel_oops",
                                "cost_report", "mem_sampler", "drop_caches"}) {
    std::string link = absl::StrCat("/usr/bin/", tool);
    syscalls::unlink(link).IgnoreError();
    RETURN_IF_ERROR(
        syscalls::symlink(absl::StrCat("/usr/local/bin/", tool), link));
  }
  syscalls::unlink("/usr/sbin/mount").IgnoreError();
  return syscalls::symlink("/usr/local/bin/nfs_backing", "/usr/sbin/mount");
}

// A sync of the exported disk before nfsd stops, as the design says: the
// export is the server's, so nothing it holds is lost to the stop.
absl::Status Stop() {
  ASSIGN_OR_RETURN(bool served, IsMounted(kExport));
  if (!served) return absl::OkStatus();
  // The client's mounts first: with nfsd stopped they would hang.
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  std::string device;
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && fields[4] == kExport) {
      // After the " - " separator: the file system's type and its source.
      std::vector<std::string_view> after = absl::StrSplit(line, " - ");
      if (after.size() == 2) {
        std::vector<std::string_view> tail = absl::StrSplit(after[1], ' ');
        if (tail.size() > 1) device = std::string(tail[1]);
      }
    }
  }
  RET_CHECK(!device.empty()) << "no source of " << kExport;
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > 4 && absl::StrContains(line, " nfs4 127.0.0.1:/exp ")) {
      RETURN_IF_ERROR(RunCommand({"/usr/bin/umount", std::string(fields[4])}));
    }
  }
  ASSIGN_OR_RETURN(FileDescriptor exported,
                   syscalls::open(kExport, O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(syscalls::syncfs(exported));
  std::cout << "NFS-STOP: 1 client unmounted, 2 syncfs of /exp\n";
  RETURN_IF_ERROR(RunCommand({"/usr/sbin/exportfs", "-ua"}));
  RETURN_IF_ERROR(RunCommand({"/usr/sbin/rpc.nfsd", "0"}));
  std::cout << "NFS-STOP: 3 exportfs -ua, 4 nfsd 0\n";
  RETURN_IF_ERROR(Mount({"-o", "remount,ro", std::string(kExport)}));
  RETURN_IF_ERROR(RunCommand({"/usr/bin/umount", std::string(kExport)}));
  std::cout << "NFS-STOP: 5 remount ro, 6 umount /exp\n";
  // The ext4 below is clean: its state and a read-only check of the disk.
  RETURN_IF_ERROR(
      RunCommand({"/usr/sbin/dumpe2fs", "-h", std::string(device)}));
  return RunCommand({"/usr/sbin/e2fsck", "-fn", std::string(device)});
}

// Runs the test script as guest/init did, with its status as this program's,
// and in an NFS guest the stop after it.
int RunScript(const std::string &mode, const std::string &script) {
  if (!mode.empty()) {
    if (absl::Status s = LinkTools(); !s.ok()) {
      std::cerr << "nfs_backing: " << s << "\n";
      return 1;
    }
  }
  const std::vector<std::string> argv = {"/bin/sh", script};
  absl::StatusOr<ProgramRun> run =
      RunProgram("/bin/sh", argv, Capture::kNothing);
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
  absl::Status status;
  if (args.size() == 3 && args[1] == "run") {
    return dcfs::RunScript(*mode, args[2]);
  }
  if (args.size() == 2 && args[1] == "stop") {
    status = dcfs::Stop();
  } else if (*mode == "nfs42" && args.size() == 3 &&
             absl::StartsWith(args[1], "/dev/vd") &&
             absl::StartsWith(args[2], "/")) {
    status = dcfs::MountBacking(args[1], args[2]);
  } else {
    std::vector<std::string> real(args.begin(), args.end());
    real[0] = std::string(dcfs::kRealMount);
    // Returns only on failure.
    status = dcfs::syscalls::execv(dcfs::kRealMount, real);
  }
  if (!status.ok()) {
    std::cerr << "nfs_backing: " << status << "\n";
    return 1;
  }
  return 0;
}
