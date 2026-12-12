// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/umount_helper.h"

#include <fcntl.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/file.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/instance_lock.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/proc_file.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"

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

// The daemon's side (HoldDaemonLock and RemoveDaemonFiles): every call is
// relative to a descriptor held from startup, the lock directory or procfs's
// root, through the backing:: wrappers (dcfs/backing_syscalls_users.txt says
// why): once the backing door is poisoned, they refuse.

// The whole text of `name` under `dir` (a procfs file), read to its end.
absl::StatusOr<std::string> ReadFileAt(const FileDescriptor &dir,
                                       std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor fd, backing::Openat(dir, name, O_RDONLY));
  std::string contents;
  // Any size reads the file to its end; procfs makes it as it is read.
  constexpr size_t kChunk = 65536;
  char buf[kChunk];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, backing::Read(fd, buf, sizeof(buf)));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

// Whether `name` in `dir` names the file `fd` is open on now (PathStillNames,
// by descriptor).
absl::StatusOr<bool> NameStillNames(const FileDescriptor &fd,
                                    const FileDescriptor &dir,
                                    std::string_view name) {
  ASSIGN_OR_RETURN(struct stat held, backing::Fstat(fd));
  absl::StatusOr<struct stat> named = backing::Fstatat(dir, name);
  if (named.ok()) return SameFile(held, *named);
  if (StatusToErrno(named.status()) == ENOENT) return false;
  return absl::StatusBuilder(named.status()) << name;
}

// Removes the `what` link a killed daemon of this device number left at
// `link` in `dir`, if there is one (HoldDaemonLock).
absl::Status RemoveStaleLink(const FileDescriptor &dir, std::string_view link,
                             std::string_view what) {
  if (absl::Status removed = backing::Unlinkat(dir, link, 0);
      !removed.ok() && StatusToErrno(removed) != ENOENT) {
    return absl::StatusBuilder(removed) << "replacing the " << what;
  }
  return absl::OkStatus();
}

// Removes one of the daemon's files in the lock directory. One that someone
// else removed already is no failure; any other failure is a warning.
void RemoveDaemonFile(const FileDescriptor &dir, std::string_view name) {
  if (absl::Status removed = backing::Unlinkat(dir, name, 0);
      !removed.ok() && StatusToErrno(removed) != ENOENT) {
    LOG(WARNING) << removed;
  }
}

// Makes the owner link (DaemonOwnerLinkPath) say that this process made the
// links of its device number, replacing one a killed daemon left. Its start
// time is read through `proc`.
absl::Status LinkOwner(const DaemonLock &lock, const FileDescriptor &proc) {
  pid_t pid = syscalls::getpid();
  ASSIGN_OR_RETURN(std::string stat,
                   ReadFileAt(proc, absl::StrCat(pid, "/stat")));
  std::optional<uint64_t> start_time = StartTimeOfStat(stat);
  if (!start_time.has_value()) {
    return InternalErrorBuilder()
           << "/proc/" << pid << "/stat has no start time: " << stat;
  }
  RETURN_IF_ERROR(RemoveStaleLink(lock.dir, lock.owner_name, "owner link"));
  return backing::Symlinkat(absl::StrCat(pid, " ", *start_time), lock.dir,
                            lock.owner_name);
}

// Makes the links of `lock`, replacing a killed daemon's. Its cache link goes
// first, then the owner link is made, then the cache link: a helper that finds
// the cache link finds its owner, and one that finds this owner never finds
// the killed daemon's database beside it.
absl::Status MakeLinks(const DaemonLock &lock, const FileDescriptor &proc,
                       std::string_view cache_db) {
  RETURN_IF_ERROR(RemoveStaleLink(lock.dir, lock.cache_name, "cache link"));
  RETURN_IF_ERROR(LinkOwner(lock, proc));
  return backing::Symlinkat(cache_db, lock.dir, lock.cache_name);
}

void SayFree(std::string_view target, std::string_view cache_name) {
  LOG(INFO) << kSelf << ": " << EscapeBytes(target) << ": the cache database "
            << cache_name << " is free; returning";
}

// Takes the lock on the lock file `lock.lock_name` of the mount on `device`,
// and returns the descriptor that holds it. Waits for an earlier daemon of
// the device number that is still shutting down (docs/design.md, "Which lock
// key").
absl::StatusOr<FileDescriptor> TakeLockFile(const DaemonLock &lock,
                                            std::string_view device) {
  bool announced = false;
  while (true) {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        backing::Openat(lock.dir, lock.lock_name, O_RDWR | O_CREAT, 0600));
    if (absl::Status locked = syscalls::flock(fd, LOCK_EX | LOCK_NB);
        !locked.ok()) {
      if (StatusToErrno(locked) != EWOULDBLOCK) {
        return absl::StatusBuilder(locked) << "locking " << lock.lock_name;
      }
      if (!announced) {
        LOG(INFO) << "The daemon of an earlier mount (device " << device
                  << ") is still shutting down (" << kDaemonLockDir << "/"
                  << lock.lock_name << " is locked); waiting for it to exit";
        announced = true;
      }
      // A signal ends the wait (EINTR): the daemon's handlers are those of a
      // shutdown request.
      RETURN_IF_ERROR(syscalls::flock(fd, LOCK_EX))
          << "waiting for the lock " << lock.lock_name;
    }
    // The holder removes the file before it exits: the file this lock is on
    // may no longer be the one at the name.
    ASSIGN_OR_RETURN(bool current,
                     NameStillNames(fd, lock.dir, lock.lock_name));
    if (current) return fd;
  }
}

// What the helper waits on for a mount, opened before the unmount.
struct WaitTarget {
  FileDescriptor fusectl;       // fusectl's root, O_PATH
  std::string connection_path;  // its connection directory's name in it
  FileDescriptor connection;    // that directory, O_PATH
  FileDescriptor cache;         // its daemon's cache database
  std::string cache_name;       // for the operator
  DaemonOwner owner;            // the daemon that made the links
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
  // The owner link first, then the cache link: HoldDaemonLock's order never
  // pairs a new owner with a killed daemon's database.
  std::optional<DaemonOwner> owner = OwnerToWaitFor(entry->device);
  if (!owner.has_value()) return std::nullopt;
  std::optional<FileDescriptor> cache = CacheToWaitFor(entry->device);
  if (!cache.has_value()) return std::nullopt;
  std::string cache_name = CacheName(*cache);
  return WaitTarget{.fusectl = *std::move(fusectl),
                    .connection_path = std::move(connection_path),
                    .connection = *std::move(connection),
                    .cache = *std::move(cache),
                    .cache_name = std::move(cache_name),
                    .owner = *owner};
}

// `umount -i` with the options given: OK if it exits 0, else its status in
// the payload (ExitStatusFor), with no message: umount printed it.
absl::Status RunUmount(const UmountArgs &args) {
  std::vector<std::string> command = {"umount", "-i"};
  command.insert(command.end(), args.forwarded.begin(), args.forwarded.end());
  command.push_back(args.target);
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    syscalls::execv(kUmountProgram, command).IgnoreError();
    syscalls::_exit(127);
  }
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

// After the unmount of `target`: waits until its daemon has let go of the
// instance lock, if the unmount ended the mount's superblock.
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
  return WaitWhileOwnerHolds(target, wait.cache, wait.cache_name, wait.owner);
}

}  // namespace

absl::StatusOr<bool> PathStillNames(const FileDescriptor &fd,
                                    std::string_view path) {
  // By /proc path, not by descriptor: a stat by descriptor is a backing call
  // (backing_syscalls.h), and the lock file, the cache database and the
  // fusectl directories are no backing files. procfs reaches an unlinked file
  // too.
  ASSIGN_OR_RETURN(struct stat held, syscalls::stat(ProcFdPath(fd)));
  absl::StatusOr<struct stat> named = syscalls::stat(path);
  if (named.ok()) return SameFile(held, *named);
  if (StatusToErrno(named.status()) == ENOENT) return false;
  return absl::StatusBuilder(named.status()) << path;
}

absl::StatusOr<std::string> CanonicalMountpoint(std::string_view mountpoint) {
  return syscalls::realpath(mountpoint);
}

absl::StatusOr<FileDescriptor> OpenDaemonLockDir(std::string_view dir) {
  // Only root reads the links: they name the cache database.
  constexpr mode_t kLockDirMode = 0700;
  absl::Status made = syscalls::mkdir(dir, kLockDirMode);
  if (!made.ok() && StatusToErrno(made) != EEXIST) {
    return absl::StatusBuilder(made) << "creating " << dir;
  }
  return backing::Openat(DirFd::Cwd(), dir, O_PATH | O_DIRECTORY);
}

absl::StatusOr<std::string> ReadMountinfoAt(const FileDescriptor &proc) {
  return ReadFileAt(proc, "self/mountinfo");
}

absl::StatusOr<DaemonLock> HoldDaemonLock(FileDescriptor dir,
                                          const FileDescriptor &proc,
                                          std::string_view mountinfo,
                                          std::string_view mountpoint,
                                          std::string_view cache_db) {
  std::optional<std::string> device =
      MountDeviceOfFuseDcfs(mountinfo, mountpoint);
  if (!device.has_value()) {
    return InternalErrorBuilder()
           << "The FUSE mount of " << EscapeBytes(mountpoint)
           << " is not in /proc/self/mountinfo";
  }
  DaemonLock lock{.dir = std::move(dir),
                  .lock_name = DaemonLockPath(*device, kInLockDir),
                  .owner_name = DaemonOwnerLinkPath(*device, kInLockDir),
                  .cache_name = DaemonCacheLinkPath(*device, kInLockDir)};
  ASSIGN_OR_RETURN(FileDescriptor fd, TakeLockFile(lock, *device));
  // Removed while still held, as a shutdown does: a daemon waiting for this
  // lock then takes it on the file at the name, and none finds a lock file
  // nobody uses. `fd` closes after it.
  absl::Cleanup remove_files = [&lock] { RemoveDaemonFiles(lock); };
  RETURN_IF_ERROR(MakeLinks(lock, proc, cache_db));
  std::move(remove_files).Cancel();
  // Never closed: the kernel releases the lock when this process exits.
  std::move(fd).Leak();
  return lock;
}

void RemoveDaemonFiles(const DaemonLock &lock) {
  // The reverse of HoldDaemonLock's order: the cache link, then its owner.
  RemoveDaemonFile(lock.dir, lock.cache_name);
  RemoveDaemonFile(lock.dir, lock.owner_name);
  RemoveDaemonFile(lock.dir, lock.lock_name);
}

absl::StatusOr<DaemonOwner> ReadDaemonOwner(std::string_view device,
                                            std::string_view dir) {
  std::string link = DaemonOwnerLinkPath(device, dir);
  ASSIGN_OR_RETURN(std::string text, syscalls::readlink(link));
  std::vector<std::string_view> fields = absl::StrSplit(text, ' ');
  DaemonOwner owner;
  if (fields.size() != 2 || !absl::SimpleAtoi(fields[0], &owner.pid) ||
      !absl::SimpleAtoi(fields[1], &owner.start_time)) {
    // Not one LinkOwner made: someone else put it there.
    return InternalErrorBuilder()
           << link << " does not say \"PID START\": " << EscapeBytes(text);
  }
  return owner;
}

std::optional<DaemonOwner> OwnerToWaitFor(std::string_view device,
                                          std::string_view dir) {
  absl::StatusOr<DaemonOwner> owner = ReadDaemonOwner(device, dir);
  if (owner.ok()) return *owner;
  if (StatusToErrno(owner.status()) == ENOENT) {
    LOG(INFO) << kSelf << ": no daemon has said it serves the mount on device "
              << device
              << " (its daemon has shut down, or is still "
                 "starting): not waiting";
  } else {
    LOG(WARNING) << kSelf << ": cannot tell which daemon serves the mount on "
                 << "device " << device << ": " << owner.status()
                 << "; not waiting for its daemon";
  }
  return std::nullopt;
}

std::string CacheName(const FileDescriptor &cache_file) {
  absl::StatusOr<std::string> name = syscalls::realpath(ProcFdPath(cache_file));
  if (name.ok()) return EscapeBytes(*name);
  return absl::StrCat("of its daemon (not named: ", name.status().ToString(),
                      ")");
}

absl::StatusOr<bool> OwnerHolds(const FileDescriptor &cache_file,
                                const DaemonOwner &owner) {
  ASSIGN_OR_RETURN(std::optional<pid_t> holder,
                   InstanceLock::Holder(cache_file));
  if (!holder.has_value() || *holder != owner.pid) return false;
  // Read after /proc/locks named the pid: if the process with it now started
  // when the owner did, it is the owner, which was alive, and so held the pid,
  // from before any other process could have taken the lock until now.
  absl::StatusOr<uint64_t> start_time = ProcessStartTime(*holder);
  if (!start_time.ok()) {
    // ENOENT: the holder has exited and been reaped since: it has let go.
    if (StatusToErrno(start_time.status()) == ENOENT) return false;
    return start_time.status();
  }
  return *start_time == owner.start_time;
}

absl::Status WaitWhileOwnerHolds(std::string_view target,
                                 const FileDescriptor &cache_file,
                                 std::string_view cache_name,
                                 const DaemonOwner &owner) {
  // The shared lock Probe or Await takes goes with `cache_file` as the helper
  // exits, before umount(8) sees it exit and anything can start the next
  // daemon.
  ASSIGN_OR_RETURN(InstanceLock::State state, InstanceLock::Probe(cache_file));
  if (state == InstanceLock::State::kFree) {
    SayFree(target, cache_name);
    return absl::OkStatus();
  }
  // Only on this mount's daemon: a database it has let go of may already be
  // another daemon's (one a person started at another mount point after a
  // kill), and the link its killed daemon left still leads to it. Once the
  // owner was seen holding it, after the link was opened, any later holder
  // started after that: a start during the unmount (formal/instance.tla).
  ASSIGN_OR_RETURN(bool owner_holds, OwnerHolds(cache_file, owner));
  if (!owner_holds) {
    // Not the owner's also if the owner let go after the Probe: probed again,
    // a lock that is free is said to be free, not another's.
    ASSIGN_OR_RETURN(state, InstanceLock::Probe(cache_file));
    if (state == InstanceLock::State::kFree) {
      SayFree(target, cache_name);
      return absl::OkStatus();
    }
    LOG(INFO) << kSelf << ": " << EscapeBytes(target) << ": its daemon (pid "
              << owner.pid << ") has let go of the cache database "
              << cache_name << ", which another process holds; returning";
    return absl::OkStatus();
  }
  LOG(INFO) << kSelf << ": " << EscapeBytes(target)
            << ": waiting for the cache database " << cache_name
            << ", held by its daemon, pid " << owner.pid;
  // Ctrl-C, or systemd killing the helper, ends the wait.
  RETURN_IF_ERROR(InstanceLock::Await(cache_file))
      << "waiting for the daemon of " << EscapeBytes(target)
      << " to let go of its cache database";
  SayFree(target, cache_name);
  return absl::OkStatus();
}

std::optional<FileDescriptor> CacheToWaitFor(std::string_view device,
                                             std::string_view dir) {
  std::string link = DaemonCacheLinkPath(device, dir);
  absl::StatusOr<FileDescriptor> opened = syscalls::open(link, O_RDONLY);
  if (!opened.ok()) {
    if (StatusToErrno(opened.status()) == ENOENT) {
      LOG(INFO) << kSelf << ": " << link
                << " leads to no file (its daemon has shut down, or is still "
                   "starting): not waiting";
    } else {
      LOG(WARNING) << kSelf << ": cannot open the cache database through "
                   << link << ": " << opened.status()
                   << "; not waiting for its daemon";
    }
    return std::nullopt;
  }
  absl::StatusOr<struct stat> st = syscalls::stat(ProcFdPath(*opened));
  if (!st.ok()) {
    // WhatToWaitFor read mountinfo, so procfs was there: it has gone from the
    // namespace since.
    LOG(WARNING) << kSelf << ": " << st.status()
                 << "; not waiting for the daemon of device " << device;
    return std::nullopt;
  }
  if (absl::StrCat(major(st->st_dev), ":", minor(st->st_dev)) == device) {
    LOG(WARNING) << kSelf << ": the cache database " << link
                 << " leads to is on the mount being unmounted: held open, it "
                    "would keep the mount busy; not waiting for its daemon";
    return std::nullopt;
  }
  return *std::move(opened);
}

absl::Status UmountAndWait(const UmountArgs &args) {
  // Whether, and for what, to wait: a dcfs mount, not lazily unmounted, in
  // this namespace. What to wait on is opened before the unmount (the daemon
  // removes its link to the cache database, the kernel the fusectl directory,
  // as the mount ends).
  std::optional<WaitTarget> wait;
  if (!args.lazy && !args.other_namespace) wait = WhatToWaitFor(args.target);
  RETURN_IF_ERROR(RunUmount(args));
  if (!wait.has_value()) return absl::OkStatus();
  return WaitForTheDaemon(args.target, *wait);
}

}  // namespace dcfs
