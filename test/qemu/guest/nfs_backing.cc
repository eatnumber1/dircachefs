// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfs_backing.h"

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/nfs_client.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

constexpr std::string_view kBusybox = "/bin/busybox";
constexpr std::string_view kDebian = "/newroot";
constexpr std::string_view kExport = "/exp";      // in the Debian tree
constexpr std::string_view kClient = "/src_nfs";  // in the Debian tree
constexpr std::string_view kServer = "127.0.0.1";

// The field of a mountinfo line that holds the mount point (proc(5): the
// fifth), and the one after " - " that holds the source (fstype, source).
constexpr size_t kMountPointField = 4;
constexpr size_t kSourceField = 1;
// " - " splits a mountinfo line into the fields before it and those after.
constexpr size_t kMountinfoHalves = 2;
// chosen: the daemons' logs are rw-r--r--.
constexpr mode_t kLogMode = 0644;
// The status a shell gives a command it could not run (sh(1)): a daemon whose
// exec failed ends with it.
constexpr int kExecFailed = 127;

std::string Outside(std::string_view in_debian) {
  return absl::StrCat(kDebian, in_debian);
}

// The line of /proc/self/mountinfo whose mount point is `target`.
absl::StatusOr<std::string> MountLine(std::string_view target) {
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > kMountPointField &&
        fields[kMountPointField] == target) {
      return std::string(line);
    }
  }
  return NotFoundErrorBuilder() << target << " is not in mountinfo";
}

bool IsMounted(std::string_view target) { return MountLine(target).ok(); }

// busybox's mount and umount, which the scripts' `mount` is in front of.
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
                   syscalls::open(log, O_WRONLY | O_CREAT | O_TRUNC, kLogMode));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid != 0) return absl::OkStatus();
  LogIfFailed(syscalls::setsid(), "a session of the daemon's own");
  LogIfFailed(syscalls::dup2(out, STDOUT_FILENO), "the daemon's output");
  LogIfFailed(syscalls::dup2(out, STDERR_FILENO), "the daemon's errors");
  LogIfFailed(syscalls::execv(argv[0], argv), "a daemon of the server");
  syscalls::_exit(kExecFailed);
}

// The guest's server: the export, nfsd, mountd, idmapd and rpcbind.
absl::Status StartServer(const NfsExport &source) {
  RETURN_IF_ERROR(
      RunCommand({"/bin/mkdir", "-p", Outside(kExport), Outside(kClient),
                  Outside("/var/lib/nfs/rpc_pipefs"), "/proc/fs/nfsd"}));
  if (source.directory.empty()) {
    // no_prefetch_block_bitmaps: the lazyinit thread the mount starts reads
    // block bitmaps a few seconds in, at a time that differs from run to run,
    // and a test that counts the disk's reads then fails by chance (testutil's
    // mount-no-prefetch, the other backings', says the same).
    RETURN_IF_ERROR(
        Busybox({"mount", "-t", "ext4", "-o", "no_prefetch_block_bitmaps",
                 source.device, Outside(kExport)}));
  } else {
    RETURN_IF_ERROR(
        Busybox({"mount", "--bind", source.directory, Outside(kExport)}));
  }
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
  if (source.manage_gids) {
    // The Debian tree has no user of that number (and may have no passwd).
    for (std::string_view file : {"/etc/passwd", "/etc/group"}) {
      std::string path = Outside(file);
      absl::StatusOr<std::string> had = ReadFileToString(path);
      std::string line =
          file == "/etc/passwd"
              ? absl::StrFormat("u%u:x:%u:%u::/:/bin/false\n", kNfsManagedUser,
                                kNfsManagedUser, kNfsManagedUser)
              : absl::StrFormat("u%u:x:%u:\n", kNfsManagedUser,
                                kNfsManagedUser);
      RETURN_IF_ERROR(
          WriteFile(path, absl::StrCat(had.ok() ? *had : "", line)));
    }
  }
  std::vector<std::string> mountd = {
      "/usr/sbin/rpc.mountd", "--no-nfs-version", "3", "--nfs-version", "4",
      "--foreground"};
  if (source.manage_gids) mountd.emplace_back("--manage-gids");
  return Daemon(InDebian(std::move(mountd)), "/tmp/mountd.log");
}

// The export's source device, from the mount table.
absl::StatusOr<std::string> ExportDevice() {
  ASSIGN_OR_RETURN(std::string line, MountLine(Outside(kExport)));
  std::vector<std::string_view> halves = absl::StrSplit(line, " - ");
  RET_CHECK_EQ(halves.size(), kMountinfoHalves) << line;
  std::vector<std::string_view> tail = absl::StrSplit(halves[1], ' ');
  RET_CHECK_GT(tail.size(), kSourceField) << line;
  return std::string(tail[kSourceField]);
}

// syncfs of the exported disk (busybox sync -f), with no descriptor of it left
// open here (umount would find the disk busy).
absl::Status SyncExport() { return Busybox({"sync", "-f", Outside(kExport)}); }

}  // namespace

namespace {
std::string &ServerDirectory() {
  static absl::NoDestructor<std::string> directory;
  return *directory;
}
}  // namespace

std::string BackingServerDir() {
  return ServerDirectory().empty() ? TestTmp() : ServerDirectory();
}

void SetBackingServerDir(std::string_view dir) {
  ServerDirectory() = std::string(dir);
}

absl::StatusOr<std::string> CmdlineValue(std::string_view name) {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  std::string prefix = absl::StrCat(name, "=");
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, prefix)) return std::string(word);
  }
  return std::string();
}

absl::StatusOr<std::string> BackingMode() {
  return CmdlineValue("dcfs_backing");
}

absl::Status EnsureDebian() {
  if (IsMounted(std::string(kDebian))) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  std::string device;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, "dcfs_rootfs=")) device = std::string(word);
  }
  RET_CHECK(!device.empty()) << "no dcfs_rootfs= on the command line";
  RETURN_IF_ERROR(RunCommand({"/bin/mkdir", "-p", std::string(kDebian)}));
  RETURN_IF_ERROR(
      Busybox({"mount", "-t", "ext4", device, std::string(kDebian)}));
  for (std::string_view dir : {"/proc", "/sys", "/dev"}) {
    RETURN_IF_ERROR(
        Busybox({"mount", "--bind", std::string(dir), Outside(dir)}));
  }
  return RunCommand({"/bin/ip", "link", "set", "lo", "up"});
}

absl::Status MountNfsBacking(const NfsExport &source, std::string_view target) {
  if (!IsMounted(Outside(kExport))) RETURN_IF_ERROR(StartServer(source));
  RETURN_IF_ERROR(RunCommand({"/bin/mkdir", "-p", std::string(target)}));
  // The client is mounted in the Debian tree, by its mount.nfs4, and the
  // mount bound to where the test wants it.
  if (!IsMounted(Outside(kClient))) {
    // As dcfs requires it of a mount (dcfs/nfs_client.h). Linux 7.3 and later
    // have the file.
    absl::Status has_file = ReadProcFile(kDirectoryDelegationsFile).status();
    RETURN_IF_ERROR(OkIfErrno(has_file, ENOENT));
    if (has_file.ok()) {
      RETURN_IF_ERROR(WriteStringToFile(kDirectoryDelegationsFile, "N"));
    }
    std::vector<std::string> args = NfsMountArgs(
        NfsClientVersion::kV42, absl::StrCat(kServer, ":", kExport), kClient);
    args.insert(args.begin(), "/usr/bin/mount");
    RETURN_IF_ERROR(RunInDebian(args));
  }
  RETURN_IF_ERROR(
      Busybox({"mount", "--bind", Outside(kClient), std::string(target)}));
  // The proof a test's log carries: the backing is NFS, at this version.
  ASSIGN_OR_RETURN(std::string line, MountLine(Outside(kClient)));
  absl::PrintF("NFS-BACKING %s: %s\n", target, line);
  RET_CHECK(absl::StrContains(line, " nfs4 ")) << line;
  RET_CHECK(absl::StrContains(line, "vers=4.2")) << line;
  return absl::OkStatus();
}

absl::Status StopNfsBacking(bool check_disk) {
  if (!IsMounted(Outside(kExport))) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string device, ExportDevice());
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(table, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() > kMountPointField &&
        absl::StrContains(line, " nfs4 127.0.0.1:/exp ")) {
      RETURN_IF_ERROR(
          Busybox({"umount", std::string(fields[kMountPointField])}));
    }
  }
  RETURN_IF_ERROR(SyncExport());
  absl::PrintF("NFS-STOP: 1 client unmounted, 2 syncfs of the export\n");
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/exportfs", "-ua"}));
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/rpc.nfsd", "0"}));
  // pkill fails for a daemon that is not there, which nothing minds.
  for (std::string daemon : {"rpc.mountd", "rpc.idmapd"}) {
    LogIfFailed(RunInDebian({"/usr/bin/pkill", "-x", daemon}),
                "a daemon that is gone already, or the end of it");
  }
  absl::PrintF(
      "NFS-STOP: 3 exportfs -ua, 4 nfsd 0, 5 mountd and idmapd gone\n");
  // A disk of the export's own is made read-only, unmounted and checked; a
  // directory bound from the test's disk (guest/init mounted it) is unbound.
  if (check_disk) {
    RETURN_IF_ERROR(Busybox({"mount", "-o", "remount,ro", Outside(kExport)}));
  }
  RETURN_IF_ERROR(Busybox({"umount", Outside(kExport)}));
  absl::PrintF("NFS-STOP: 6 %s\n",
               check_disk ? "remount ro, umount" : "unbound");
  RETURN_IF_ERROR(RunInDebian({"/usr/sbin/dumpe2fs", "-h", device}));
  if (!check_disk) return absl::OkStatus();
  return RunInDebian({"/usr/sbin/e2fsck", "-fn", device});
}

}  // namespace dcfs
