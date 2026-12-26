// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/umount_helper.h"

#include <fcntl.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/file.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/syscalls_flock.h"

namespace dcfs {
namespace {

// umount(8), run by this path: the helper runs as root or as the user who ran
// umount, with no PATH of its own; /bin is a symlink to /usr/bin on merged-usr
// systems.
constexpr char kUmountProgram[] = "/bin/umount";
// fusectl, where the kernel keeps a directory per FUSE connection, named by the
// connection's device number (the minor, for an anonymous device).
constexpr std::string_view kFuseConnections = "/sys/fs/fuse/connections";
// The helper's lines start with its name, as umount(8)'s start with "umount:"
// (under -v, with Abseil's own prefix turned off: dcfs/main.cc).
constexpr std::string_view kSelf = kUmountFuseDcfsHelperName;

bool SameFile(const struct stat &a, const struct stat &b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

// The daemon's names in its lock directory: the lock file's or a link's
// (DaemonLockPath and its kin) relative to the directory.
constexpr std::string_view kInLockDir = ".";

// The daemon's side (PublishDaemonFiles and RemoveDaemonFiles): every call is
// relative to a descriptor held from startup, the lock directory or procfs's
// root, through the Backing* wrappers (dcfs/backing_syscalls_users.txt says
// why).

// The whole text of `name` under `dir` (a procfs file), read to its end.
absl::StatusOr<std::string> ReadFileAt(const FileDescriptor &dir,
                                       std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(dir, name, O_RDONLY));
  std::string contents;
  // Any size reads the file to its end; procfs makes it as it is read.
  constexpr size_t kChunk = 65536;
  char buf[kChunk];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, BackingRead(fd, buf, sizeof(buf)));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

// Whether `name` in `dir` names the file `fd` is open on now (PathStillNames,
// by descriptor).
absl::StatusOr<bool> NameStillNames(const FileDescriptor &fd,
                                    const FileDescriptor &dir,
                                    std::string_view name) {
  ASSIGN_OR_RETURN(struct stat held, BackingFstat(fd));
  absl::StatusOr<struct stat> named = BackingFstatat(dir, name);
  if (named.ok()) return SameFile(held, *named);
  if (StatusToErrno(named.status()) == ENOENT) return false;
  return absl::StatusBuilder(named.status()) << name;
}

// Removes one of the daemon's files in the lock directory. One that someone
// else removed already is no failure; any other failure is a warning.
void RemoveDaemonFile(const FileDescriptor &dir, std::string_view name) {
  if (absl::Status removed = BackingUnlinkat(dir, name, 0);
      !removed.ok() && StatusToErrno(removed) != ENOENT) {
    LOG(WARNING) << removed;
  }
}

// Takes the lock of `old`, the file found at `lock.lock_name`, waiting while
// a process holds it: an earlier daemon of the device number still shutting
// down (said once, `announced`), or another start putting its own file
// there. A signal ends the wait (EINTR): the daemon's handlers are those of a
// shutdown request.
absl::Status LockOldFile(const FileDescriptor &old, const DaemonLock &lock,
                         bool &announced) {
  absl::Status locked = syscalls::flock(old, LOCK_EX | LOCK_NB);
  if (locked.ok()) return absl::OkStatus();
  if (StatusToErrno(locked) != EWOULDBLOCK) {
    return absl::StatusBuilder(locked) << "locking " << lock.lock_name;
  }
  if (!announced) {
    LOG(INFO) << "The daemon of an earlier mount (device " << lock.device
              << ") is still shutting down (" << kDaemonLockDir << "/"
              << lock.lock_name << " is locked); waiting for it to exit";
    announced = true;
  }
  return absl::StatusBuilder(syscalls::flock(old, LOCK_EX))
         << "waiting for the lock " << lock.lock_name;
}

// Puts the lock file of `pending` at `lock.lock_name`, the device's name
// (PublishDaemonFiles). Invariants it keeps, with every other daemon's start
// and shutdown (formal/instance.tla, LockHeldWhileNamed and NamedToOwn):
// the file at the name is replaced only by a process that holds the lock of
// the file there and has seen that it is still the one at the name, and a
// name with no file is filled only by a rename that does not replace. So no
// two starts of a device number both put their own there, and none replaces
// the file of a daemon that is still alive (it holds its lock until it
// exits, and removes its file before).
absl::Status PutLockFileInPlace(const DaemonLock &lock,
                                const PendingDaemonFiles &pending) {
  bool announced = false;
  while (true) {
    absl::StatusOr<FileDescriptor> old =
        BackingOpenat(lock.dir, lock.lock_name, O_RDWR);
    if (!old.ok()) {
      if (StatusToErrno(old.status()) != ENOENT) {
        return absl::StatusBuilder(old.status())
               << "opening " << lock.lock_name;
      }
      absl::Status renamed =
          BackingRenameat2(lock.dir, pending.lock_name, lock.dir,
                           lock.lock_name, RENAME_NOREPLACE);
      // EEXIST: another start of the device number put its own there since
      // the open; its lock is the one to take.
      if (StatusToErrno(renamed) == EEXIST) continue;
      return absl::StatusBuilder(renamed)
             << "putting the lock file in place as " << lock.lock_name;
    }
    RETURN_IF_ERROR(LockOldFile(*old, lock, announced));
    // Its holder removes the file before it exits, and another start may
    // have replaced it while this one waited: only the file still at the
    // name may be replaced.
    ASSIGN_OR_RETURN(bool current,
                     NameStillNames(*old, lock.dir, lock.lock_name));
    if (!current) continue;
    // Over the file whose lock this process holds; `old` closes after, so
    // its lock goes only once this daemon's own is at the name.
    return absl::StatusBuilder(BackingRenameat2(lock.dir, pending.lock_name,
                                                lock.dir, lock.lock_name, 0))
           << "putting the lock file in place as " << lock.lock_name;
  }
}

// What the helper waits on for a mount, opened before the unmount.
struct WaitTarget {
  FileDescriptor fusectl;       // fusectl's root, O_PATH
  std::string connection_path;  // its connection directory's name in it
  FileDescriptor connection;    // that directory, O_PATH
  // The lock file at the device's name, whose flock is free once its maker
  // runs no more code (LockFileToWaitFor, WaitWhileMakerRuns).
  FileDescriptor lock_file;
};

// What to wait on for the unmount of `target`: nullopt if it is not a dcfs
// mount, or if nothing can tell when its daemon is done (each case is logged:
// at INFO, which -v shows, when it is how things are; at WARNING when
// something is wrong).
std::optional<WaitTarget> WhatToWaitFor(std::string_view target) {
  absl::StatusOr<std::string> mountinfo = ReadMountinfo();
  if (!mountinfo.ok()) {
    // No procfs (a chroot without /proc).
    LOG(INFO) << kSelf << ": " << mountinfo.status() << "; not waiting";
    return std::nullopt;
  }
  std::optional<MountEntry> entry = TopmostMountEntry(*mountinfo, target);
  if (!entry.has_value()) {
    // Not as given (a symbolic link, a relative path): its canonical form.
    // Only when nothing is mounted at the path as it stands: resolving the
    // path of another filesystem's mount point can ask a server that is not
    // answering.
    if (absl::StatusOr<std::string> canonical = syscalls::realpath(target);
        canonical.ok()) {
      entry = TopmostMountEntry(*mountinfo, *canonical);
    }
  }
  // Not dcfs's: umount.fuse runs for every FUSE mount, and has nothing to say.
  if (!entry.has_value() || entry->fstype != "fuse.dcfs") return std::nullopt;
  LOG(INFO) << kSelf << ": unmounting " << EscapeBytes(target)
            << ", dcfs on device " << entry->device;
  // fusectl's root first, and the connection through it: both are of the one
  // fusectl, so a root that still names itself at the end is the filesystem
  // the connection was in.
  absl::StatusOr<FileDescriptor> fusectl =
      syscalls::open(kFuseConnections, O_PATH | O_DIRECTORY);
  std::string connection_name =
      entry->device.substr(entry->device.find(':') + 1);
  std::string connection_path =
      absl::StrCat(kFuseConnections, "/", connection_name);
  absl::StatusOr<FileDescriptor> connection =
      fusectl.ok() ? syscalls::open(absl::StrCat(ProcFdPath(*fusectl), "/",
                                                 connection_name),
                                    O_PATH | O_DIRECTORY)
                   : absl::StatusOr<FileDescriptor>(fusectl.status());
  if (!connection.ok()) {
    LOG(INFO) << kSelf << ": " << EscapeBytes(target)
              << ": no FUSE connection at " << connection_path << " ("
              << connection.status()
              << "; is fusectl mounted?): not waiting for its daemon";
    return std::nullopt;
  }
  LOG(INFO) << kSelf << ": " << EscapeBytes(target)
            << ": its FUSE connection is " << connection_path;
  std::optional<FileDescriptor> lock_file = LockFileToWaitFor(entry->device);
  if (!lock_file.has_value()) return std::nullopt;
  return WaitTarget{.fusectl = *std::move(fusectl),
                    .connection_path = std::move(connection_path),
                    .connection = *std::move(connection),
                    .lock_file = *std::move(lock_file)};
}

// `umount -i` with the options given: OK if it exits 0, else its status in
// the payload (ExitStatusFor), with no message: umount printed it. An umount
// that could not be started is an error that says so.
absl::Status RunUmount(const UmountArgs &args) {
  std::vector<std::string> command = {"umount", "-i"};
  command.insert(command.end(), args.forwarded.begin(), args.forwarded.end());
  command.push_back(args.target);
  // posix_spawn, not fork and execv: a program that cannot be started comes
  // back here as an error (and is said), not as the child's exit 127, which
  // nothing would have printed. The caller's environment, signal mask and
  // dispositions are the child's, as execv's.
  ASSIGN_OR_RETURN(
      pid_t child,
      syscalls::posix_spawn(kUmountProgram, {}, command, CallersEnvironment()),
      _ << "running " << kUmountProgram);
  // No EINTR: the helper installs no signal handler, so a signal either ends
  // the process or the kernel restarts the call.
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status())
      << "while waiting for " << kUmountProgram;
  if (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0) {
    return absl::OkStatus();
  }
  return NativeMountError(
      WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : 32, "");
}

// After the unmount of `target`: waits until the daemon whose lock file was
// at its device's name runs no more code, if the unmount ended the mount's
// superblock.
absl::Status WaitForTheDaemon(std::string_view target, const WaitTarget &wait) {
  // Did this unmount end the superblock? The connection's directory has no
  // name in fusectl then (the kernel unnames it as the last mount's superblock
  // is killed): its name leads nowhere, or, if another connection took the
  // device number, to another directory. A bind mount, an rbind, a copy in
  // another namespace or `-r` on a busy mount leave it, and the daemon serving
  // it. Not the held directory's link count, which only newer kernels clear.
  ASSIGN_OR_RETURN(bool named,
                   PathStillNames(wait.connection, wait.connection_path));
  if (named) {
    LOG(INFO) << kSelf << ": " << EscapeBytes(target)
              << " is still mounted elsewhere (a bind mount, another mount "
                 "namespace, or -r on a busy mount): its daemon still serves "
                 "it; not waiting";
    return absl::OkStatus();
  }
  // The same answer (no such name) comes if fusectl itself was unmounted while
  // the daemon still serves: only a fusectl still there can say it ended.
  ASSIGN_OR_RETURN(bool fusectl_named,
                   PathStillNames(wait.fusectl, kFuseConnections));
  if (!fusectl_named) {
    LOG(INFO) << kSelf << ": " << EscapeBytes(target)
              << ": fusectl went away: cannot tell; not waiting";
    return absl::OkStatus();
  }
  return WaitWhileMakerRuns(target, wait.lock_file);
}

}  // namespace

absl::StatusOr<bool> PathStillNames(const FileDescriptor &fd,
                                    std::string_view path) {
  // By /proc path, not by descriptor: a stat by descriptor is a backing call
  // (backing_syscalls.h), and the fusectl directories are no backing files.
  // procfs reaches an unlinked file too.
  ASSIGN_OR_RETURN(struct stat held, syscalls::stat(ProcFdPath(fd)));
  absl::StatusOr<struct stat> named = syscalls::stat(path);
  if (named.ok()) return SameFile(held, *named);
  if (StatusToErrno(named.status()) == ENOENT) return false;
  return absl::StatusBuilder(named.status()) << path;
}

absl::StatusOr<std::string> CanonicalMountpoint(std::string_view mountpoint) {
  return syscalls::realpath(mountpoint);
}

bool SayMountLeft(std::string_view mountinfo, std::string_view mountpoint,
                  std::string_view device, absl::LogSeverity severity) {
  std::optional<MountEntry> entry = TopmostMountEntry(mountinfo, mountpoint);
  if (!entry.has_value() || entry->fstype != "fuse.dcfs" ||
      entry->device != device) {
    return false;
  }
  std::string said = absl::StrCat("the mount at ", EscapeBytes(mountpoint),
                                  " is left for umount: dcfs does not "
                                  "unmount itself");
  switch (severity) {
    case absl::LogSeverity::kInfo:
      LOG(INFO) << said;
      break;
    case absl::LogSeverity::kWarning:
      LOG(WARNING) << said;
      break;
    default:
      LOG(ERROR) << said;
      break;
  }
  return true;
}

absl::StatusOr<FileDescriptor> OpenDaemonLockDir(std::string_view dir) {
  // Only root's: a lock file there is waited for by every unmount of its
  // device number.
  constexpr mode_t kLockDirMode = 0700;
  absl::Status made = syscalls::mkdir(dir, kLockDirMode);
  if (!made.ok() && StatusToErrno(made) != EEXIST) {
    return absl::StatusBuilder(made) << "creating " << dir;
  }
  return BackingOpenat(DirFd::kCwd, dir, O_PATH | O_DIRECTORY);
}

absl::StatusOr<std::string> ReadMountinfoAt(const FileDescriptor &proc) {
  return ReadFileAt(proc, "self/mountinfo");
}

PendingDaemonFiles::~PendingDaemonFiles() {
  // While `lock` still holds its lock. PrepareDaemonFiles sets `dir` only
  // with `lock_name`, the file it made; PublishDaemonFiles takes `dir`.
  if (dir.valid()) RemoveDaemonFile(dir, lock_name);
}

absl::StatusOr<PendingDaemonFiles> PrepareDaemonFiles(FileDescriptor dir) {
  // 128 random bits, so that a start never touches a file it did not make:
  // made with O_EXCL, and a name that is there already is another process's,
  // never removed (formal/instance.tla gives each daemon a pending file of
  // its own).
  std::array<uint8_t, sizeof(std::array<uint64_t, 2>)> bits = {};
  RETURN_IF_ERROR(syscalls::getrandom(bits));
  auto [high, low] = std::bit_cast<std::array<uint64_t, 2>>(bits);
  std::string lock_name = absl::StrFormat("pending-%016x%016x.lock", high, low);
  ASSIGN_OR_RETURN(
      FileDescriptor lock,
      BackingOpenat(dir, lock_name, O_RDWR | O_CREAT | O_EXCL, 0600),
      _ << "making the lock file " << kDaemonLockDir << "/" << lock_name);
  // From here its destructor removes the file on any failure.
  PendingDaemonFiles pending;
  pending.dir = std::move(dir);
  pending.lock = std::move(lock);
  pending.lock_name = std::move(lock_name);
  RETURN_IF_ERROR(syscalls::flock(pending.lock, LOCK_EX | LOCK_NB))
      << "locking " << kDaemonLockDir << "/" << pending.lock_name;
  return pending;
}

absl::StatusOr<DaemonLock> PublishDaemonFiles(PendingDaemonFiles pending,
                                              std::string_view mountinfo,
                                              std::string_view mountpoint) {
  std::optional<std::string> device =
      MountDeviceOfFuseDcfs(mountinfo, mountpoint);
  if (!device.has_value()) {
    return InternalErrorBuilder()
           << "The FUSE mount of " << EscapeBytes(mountpoint)
           << " is not in /proc/self/mountinfo";
  }
  DaemonLock lock{.device = *device,
                  .dir = std::move(pending.dir),
                  .lock_name = DaemonLockPath(*device, kInLockDir)};
  // The pending name, on a failure: `pending` no longer holds the directory.
  // Runs before `pending.lock` closes, as the parameter outlives the body.
  // The device's name stays: it is another daemon's (formal/instance.tla,
  // PublishFails).
  absl::Cleanup remove_pending = [&lock, &pending] {
    RemoveDaemonFile(lock.dir, pending.lock_name);
  };
  RETURN_IF_ERROR(PutLockFileInPlace(lock, pending));
  std::move(remove_pending).Cancel();
  // The lock file is at the device's name, and its descriptor is never
  // closed: the kernel releases its flock only as it tears this process
  // down, so a helper whose flock of the file is granted knows this daemon
  // runs no more code (docs/design.md, "Unmount"; formal/instance.tla,
  // MakerStopped and the known bug instance_release_lock_file_in_user_code).
  std::move(pending.lock).Leak();
  return lock;
}

void RemoveDaemonFiles(const DaemonLock &lock) {
  RemoveDaemonFile(lock.dir, lock.lock_name);
}

std::optional<FileDescriptor> LockFileToWaitFor(std::string_view device,
                                                std::string_view dir) {
  std::string path = DaemonLockPath(device, dir);
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  if (fd.ok()) return *std::move(fd);
  if (StatusToErrno(fd.status()) == ENOENT) {
    LOG(INFO) << kSelf << ": no daemon's lock file is at device " << device
              << " (its daemon has shut down, or is still starting): not "
                 "waiting";
  } else {
    LOG(WARNING) << kSelf << ": cannot open the lock file of device " << device
                 << ": " << fd.status() << "; not waiting for its daemon";
  }
  return std::nullopt;
}

absl::Status WaitWhileMakerRuns(std::string_view target,
                                const FileDescriptor &lock_file) {
  LOG(INFO) << kSelf << ": " << EscapeBytes(target)
            << ": waiting for the daemon its lock file names to exit";
  // Its maker holds the file's flock from the moment the file is at the
  // device's name until the kernel tears it down (PublishDaemonFiles never
  // closes it), so the flock is granted only once the maker runs no more
  // code and will not touch its database again. After its orderly exit its
  // instance lock is free too: the daemon lets go of it in its own code
  // first (dcfs/main.cc). After a kill, not always: the kernel lets go of a
  // dying process's descriptors one at a time, and a start in that instant
  // is refused (docs/design.md, a stated limit). A shared lock: other
  // helpers' waits do not exclude each other. Ctrl-C, or systemd killing the
  // helper, ends the wait.
  RETURN_IF_ERROR(syscalls::flock(lock_file, LOCK_SH))
      << "waiting for the daemon of " << EscapeBytes(target) << " to exit";
  // Let go at once: a start of the device number waits for this lock too.
  // An unlock of a lock this descriptor holds does not fail; were it to, the
  // lock stays until the helper exits, which the log says.
  LogIfFailed(syscalls::flock(lock_file, LOCK_UN),
              "the daemon's lock file stays locked until this helper exits, "
              "and a start of its device waits for that");
  LOG(INFO) << kSelf << ": " << EscapeBytes(target)
            << ": its daemon has exited; returning";
  return absl::OkStatus();
}

absl::Status UmountAndWait(const UmountArgs &args) {
  // Whether, and for what, to wait: a dcfs mount, not lazily unmounted, in
  // this namespace. What to wait on is opened before the unmount (the daemon
  // removes its lock file, the kernel the fusectl directory, as the mount
  // ends).
  std::optional<WaitTarget> wait;
  if (!args.lazy && !args.other_namespace) wait = WhatToWaitFor(args.target);
  RETURN_IF_ERROR(RunUmount(args));
  if (!wait.has_value()) return absl::OkStatus();
  return WaitForTheDaemon(args.target, *wait);
}

}  // namespace dcfs
