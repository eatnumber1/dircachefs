// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>

// include-cleaner attributes SIG_BLOCK to <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header.
#include <signal.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/flags/usage_config.h"
#include "absl/log/globals.h"
#include "absl/log/initialize.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/proc_file.h"
#include "bedrock/proc_status.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/termination_signals.h"
#include "dcfs/absolute_paths.h"
#include "dcfs/backing.h"
#include "dcfs/cache_fs_regime.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fsck.h"
#include "dcfs/fuse_dispatch.h"
#include "dcfs/held_mounts.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_context.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_flags.h"
#include "dcfs/mount_options.h"
#include "dcfs/mountpoints.h"
#include "dcfs/mounts_below.h"
#include "dcfs/nfs_client.h"
#include "dcfs/protocol_events.h"
#include "dcfs/remount.h"
#include "dcfs/silly_renames.h"
#include "dcfs/sqlite.h"
#include "dcfs/sqlite_files_at.h"
#include "dcfs/startup_channel.h"
#include "dcfs/superblock_probe.h"
#include "dcfs/syscalls_timerfd.h"
#include "dcfs/syslog_sink.h"
#include "dcfs/umount_helper.h"
#include "dcfs/version.h"
#include "fusewire/fuse_mount.h"
#include "fusewire/interrupts.h"
#include "fusewire/kernel_cache.h"
#include "fusewire/session_loop.h"

namespace dcfs {
namespace {

// A command-line mistake of the plain `dcfs` binary (everything else is
// started as mount.dcfs): the usage message, then the error.
absl::Status UsageError(std::string_view message) {
  absl::FPrintF(stderr, "%s\n", absl::ProgramUsageMessage());
  return InvalidArgumentErrorBuilder() << message;
}

// A /proc/sys value (its first 64 bytes), without
// surrounding whitespace. Read by path: startup is the one time dcfs uses
// paths.
absl::StatusOr<std::string> ReadProcValue(const char *path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  absl::FixedArray<char> buf(64);
  ASSIGN_OR_RETURN(size_t n, BackingPread(fd, buf.data(), buf.size(), 0));
  return std::string(
      absl::StripAsciiWhitespace(std::string_view(buf.data(), n)));
}

// The cache files must grant no access beyond what the backing root
// directory (SOURCE's root) grants: the owner must be root or the backing
// root's owner; group read/write only if the group is the directory's group
// and the directory grants its group read/write respectively; other
// read/write only if the directory grants others the same. A violation is
// an error naming both permission sets. (Creation is 0600, which always
// passes.)
absl::Status CheckNoMoreAccessThanRoot(const std::string &path,
                                       const struct stat &st,
                                       const struct stat &root) {
  std::string reason;
  const mode_t m = st.st_mode;
  const mode_t rm = root.st_mode;
  if (st.st_uid != 0 && st.st_uid != root.st_uid) {
    reason = absl::StrCat("owned by uid ", st.st_uid,
                          ", which is neither root nor the backing root's "
                          "owner");
  } else if ((m & (S_IRGRP | S_IWGRP)) != 0 && st.st_gid != root.st_gid) {
    reason = absl::StrCat("grants group access to gid ", st.st_gid,
                          ", not the backing root's group");
  } else if ((m & S_IRGRP) != 0 && (rm & S_IRGRP) == 0) {
    reason = "grants group read the backing root does not";
  } else if ((m & S_IWGRP) != 0 && (rm & S_IWGRP) == 0) {
    reason = "grants group write the backing root does not";
  } else if ((m & S_IROTH) != 0 && (rm & S_IROTH) == 0) {
    reason = "grants others read the backing root does not";
  } else if ((m & S_IWOTH) != 0 && (rm & S_IWOTH) == 0) {
    reason = "grants others write the backing root does not";
  }
  if (reason.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << path << " grants more access than the backing root directory ("
         << reason << "): " << path << " is mode "
         << absl::StrFormat("0%o", m & 07777) << " uid " << st.st_uid << " gid "
         << st.st_gid << "; the backing root is mode "
         << absl::StrFormat("0%o", rm & 07777) << " uid " << root.st_uid
         << " gid " << root.st_gid;
}

// Opens `path` -- the cache database itself, or one of its -wal/-shm
// companions -- hardened against a hostile cache directory (one writable
// by, or already containing files from, another local user): O_NOFOLLOW so
// a symlink left in `path`'s place is never followed (ELOOP, turned into a
// clear refusal below; the link's target is never touched, since it's
// never opened), plus a check that whatever is actually there is a plain
// file owned by root -- not one another user pre-created to read or tamper
// with the cache, or to have dcfs write through as root.
//
// If `create`, a missing file is created mode 0600 (O_CREAT); otherwise a
// missing file is not an error at all -- an invalid (unopened)
// FileDescriptor is returned -- since this is also used to check an
// existing -wal/-shm before SQLite gets a chance to open them, and most of
// the time there won't be one yet (SQLite creates them itself, inheriting
// the main file's mode, already fixed up by the time SQLite opens it).
//
// Existing files must also pass CheckNoMoreAccessThanRoot against
// `backing_root` (the SOURCE root directory's stat), else startup is
// refused.
//
// An existing file passing that but not mode 0600 -- a cache
// database (or -wal/-shm) made before this check existed -- is fchmod'd to
// 0600, with a WARNING; this is the only case that changes something
// instead of refusing to start.
absl::StatusOr<FileDescriptor> OpenHardenedCacheFile(
    const std::string &path, bool create, const struct stat &backing_root) {
  int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW;
  if (create) flags |= O_CREAT;
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::Cwd(), path, flags, 0600);
  if (!opened.ok()) {
    const int err = StatusToErrno(opened.status());
    if (!create && err == ENOENT) {
      return FileDescriptor();
    }
    if (err == ELOOP) {
      return FailedPreconditionErrorBuilder()
             << path
             << " is a symlink; refusing to open a cache file through a "
                "symlink (another local user could have pointed it anywhere)";
    }
    return opened.status();
  }
  FileDescriptor result = *std::move(opened);
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(result));
  if (!S_ISREG(st.st_mode)) {
    return FailedPreconditionErrorBuilder() << path << " is not a regular file";
  }
  RETURN_IF_ERROR(CheckNoMoreAccessThanRoot(path, st, backing_root));
  if ((st.st_mode & 07777) != 0600) {
    RETURN_IF_ERROR(BackingFchmod(result, 0600));
    LOG(WARNING) << path << " was mode "
                 << absl::StrFormat("0%o", st.st_mode & 07777)
                 << "; tightened to 0600 (it holds cache data as sensitive "
                    "as --source)";
  }
  return result;
}

void InstallFlagsUsageConfig() {
  absl::FlagsUsageConfig config;
  config.version_string = [] { return absl::StrCat("dcfs ", kVersion, "\n"); };
  absl::SetFlagsUsageConfig(config);
}

// Raises RLIMIT_NOFILE as far as the kernel allows (fs.nr_open, which root
// may also set as the hard limit). DirCacheFS holds one descriptor per file
// written during the run until the kernel forgets the file -- design.md
// "mmap after close" (held-fd workaround) -- as many as the kernel's inode
// cache keeps, which the default soft limit of 1024 would cap. It also
// holds one for each btrfs subvolume it has handed out, until it stops
// (DirCacheFS::pins_; F1549), from the reserve the held-file cap leaves
// (DirCacheFS::DefaultMaxHeldFds). A failure only means fewer held
// descriptors (those files' FORGET then marks their attributes unknown
// instead), so it is logged, not fatal.
void RaiseFileLimit() {
  absl::StatusOr<struct rlimit> current = syscalls::getrlimit(RLIMIT_NOFILE);
  if (!current.ok()) {
    LOG(WARNING) << current.status();
    return;
  }
  const struct rlimit limit = *current;
  rlim_t want = limit.rlim_max;
  if (absl::StatusOr<std::string> value = ReadProcValue("/proc/sys/fs/nr_open");
      value.ok()) {
    uint64_t nr_open = 0;
    if (absl::SimpleAtoi(*value, &nr_open) && nr_open > want) {
      want = static_cast<rlim_t>(nr_open);
    }
  } else {
    LOG(WARNING) << "fs.nr_open: " << value.status();
  }
  struct rlimit raised = {.rlim_cur = want, .rlim_max = want};
  absl::Status first = syscalls::setrlimit(RLIMIT_NOFILE, raised);
  if (first.ok()) return;
  // Not to fs.nr_open (no CAP_SYS_RESOURCE, as in a container): as far
  // as the hard limit allows, and say so either way, since the held
  // descriptors' cap (DirCacheFS::DefaultMaxHeldFds) follows from it.
  raised = {.rlim_cur = limit.rlim_max, .rlim_max = limit.rlim_max};
  absl::Status second = syscalls::setrlimit(RLIMIT_NOFILE, raised);
  if (second.ok()) {
    LOG(WARNING) << "could not raise RLIMIT_NOFILE to fs.nr_open (" << want
                 << "): " << first << "; raised the soft limit "
                 << "to the hard limit, " << limit.rlim_max;
  } else {
    LOG(WARNING) << "could not raise RLIMIT_NOFILE (soft " << limit.rlim_cur
                 << ", hard " << limit.rlim_max << ") to fs.nr_open (" << want
                 << "): " << first << ", nor to the hard limit: " << second;
  }
}

// What the daemon reaches after its mount by descriptor, opened at startup
// (docs/rules/design/fds-never-paths.md): its one /proc, this pid
// namespace's (ProcDir::Open refuses any other), through which it
// reads its callers' credentials (DirCacheFS::Options::proc_dir), its own
// mount table and its start time; its lock directory, /run/dcfs
// (dcfs/umount_helper.h); and /dev/null, which takes /dev/fuse's place at
// shutdown (AbortConnection).
struct DaemonDirs {
  ProcDir proc;
  FileDescriptor lock_dir;
  FileDescriptor dev_null;
};

absl::StatusOr<DaemonDirs> OpenDaemonDirs() {
  ASSIGN_OR_RETURN(ProcDir proc, ProcDir::Open());
  ASSIGN_OR_RETURN(FileDescriptor lock_dir, OpenDaemonLockDir());
  ASSIGN_OR_RETURN(FileDescriptor dev_null,
                   BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDWR));
  return DaemonDirs{.proc = std::move(proc),
                    .lock_dir = std::move(lock_dir),
                    .dev_null = std::move(dev_null)};
}

// Ends the connection: a request to the dead mount fails with ENOTCONN at
// once instead of waiting. The session's end runs DirCacheFS::Destroy
// (SessionLoop::Finish), whose backing closes still go to `device`'s number,
// so /dev/null is dup2'd onto it rather than closing it: the number stays
// this daemon's, and no file opened meanwhile can take it. That closes the
// device's only descriptor (no clone_fd: SessionLoop is single-threaded; no
// io_uring: Init does not grant FUSE_OVER_IO_URING; the kernel holds none
// past the mount), and its release aborts the connection (Linux 7.3-rc7,
// fs/fuse/dev.c:fuse_dev_release). CloseDevice closes the /dev/null at the end.
// Pinned: DeadMountFactsTest.CachedNamesAndAttributesAnswerTheRestIsENOTCONN
void AbortConnection(const FileDescriptor &device,
                     const FileDescriptor &dev_null) {
  if (absl::Status replaced = syscalls::dup2(dev_null, device);
      !replaced.ok()) {
    LOG(WARNING) << "could not close /dev/fuse before the session's end: "
                 << replaced;
  }
}

// The mount (fusewire/fuse_mount.h): opens the FUSE device and mounts it at
// `mountpoint`, a directory, with the source `source` (SOURCE as written:
// mountinfo's source field), the mountflags `flags` (MountFlagWord) and
// FuseMountData of `options`. Returns the device, which serves the mount's
// connection. An error names the device or the mount point: the device
// cannot be opened (ENOENT, ENODEV: FUSE is not in the kernel), or the
// kernel refused the mount, which ExplainContextFailure explains for
// `context` (the device's open has nothing of it); nothing is then mounted,
// and the device is closed.
absl::StatusOr<FileDescriptor> MountFuse(
    std::string_view source, std::string_view mountpoint, uint64_t flags,
    std::span<const std::string> options,
    const std::optional<ContextChoice> &context) {
  // O_CLOEXEC, as libfuse's.
  ASSIGN_OR_RETURN(FileDescriptor device,
                   BackingOpenat(DirFd::Cwd(), kFuseDevice, O_RDWR | O_CLOEXEC),
                   _ << "opening the FUSE device \"" << kFuseDevice << "\"");
  std::string data = FuseMountData(options, syscalls::FuseDeviceOption(device),
                                   syscalls::getuid(), syscalls::getgid());
  std::string source_str(source);
  std::string type(kFuseMountType);
  if (absl::Status mounted = BackingMount(source_str.c_str(), mountpoint,
                                          type.c_str(), flags, data.c_str());
      !mounted.ok()) {
    return ExplainContextFailure(absl::StatusBuilder(mounted)
                                     << "mounting " << source << " at "
                                     << mountpoint << " (" << type << ")",
                                 context);
  }
  return device;
}

// Closes the device's descriptor (by now a /dev/null: AbortConnection) at
// the session's end (where libfuse's fuse_session_destroy closed it). The
// DirCacheFS and the loop that were given it may outlive it: a call of
// theirs on it now fails with EBADF, and none is made. The close cannot
// fail: the descriptor is open (closed only here, once), and neither
// /dev/null nor /dev/fuse (if the dup2 failed) has a flush to report an
// error from (Linux v7.3-rc7, drivers/char/mem.c null_fops and
// fs/fuse/dev.c fuse_dev_operations define none; close(2) fails only with
// EBADF, EINTR or a flush's error). Were it to, the log says so (the
// descriptor is freed even then: close(2), NOTES).
void CloseDevice(FileDescriptor &device) {
  LogIfFailed(device.Close(), "the close of the device's descriptor");
}

// Says, at shutdown, that the mount is left for umount (SayMountLeft): at
// INFO, at ERROR when dcfs never `served` it (its INIT unanswered). Returns
// whether the mount is gone: false also when it cannot tell.
bool SayHowTheMountIsLeft(const FileDescriptor &proc,
                          std::string_view mountpoint, std::string_view device,
                          bool served) {
  absl::StatusOr<std::string> mountinfo = ReadMountinfoAt(proc);
  if (!mountinfo.ok()) {
    LOG(WARNING) << "cannot tell whether the mount at " << mountpoint
                 << " is left for umount: " << mountinfo.status();
    return false;
  }
  return !SayMountLeft(
      *mountinfo, mountpoint, device,
      served ? absl::LogSeverity::kInfo : absl::LogSeverity::kError);
}

// Everything one mount needs, as the wrapper parsed it.
struct MountRequest {
  const HelperArgs &args;
  const HelperOptions &options;
  // Told when dcfs answers FUSE_INIT, or fails to start.
  StartupReporter &reporter;
  // Held from startup (OpenDaemonDirs); PrepareDaemonFiles takes the lock
  // directory.
  DaemonDirs &dirs;
};

// The text of the last ERROR logged while it lives: SessionLoop logs why it
// refuses the kernel's FUSE_INIT (DirCacheFS::Init's reason, or the
// protocol's version), and the wrapper should print that, not just the
// loop's EPROTO.
class LastErrorSink : public absl::LogSink {
 public:
  LastErrorSink() { absl::AddLogSink(this); }
  LastErrorSink(const LastErrorSink &) = delete;
  LastErrorSink &operator=(const LastErrorSink &) = delete;
  LastErrorSink(LastErrorSink &&) = delete;
  LastErrorSink &operator=(LastErrorSink &&) = delete;
  ~LastErrorSink() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      text = std::string(entry.text_message());
    }
  }
  std::string text;
};

// The active security modules, comma separated (securityfs).
constexpr std::string_view kActiveSecurityModules = "/sys/kernel/security/lsm";

// What the dcfs mount is given of its own, decided from the clone of the
// backing mount and the helper's options.
struct MountChoice {
  // The nosuid, nodev and noexec of the dcfs mount.
  MountFlags flags;
  // dcfs.context as the mount's data has it, and whether SELinux is active.
  std::optional<ContextChoice> context;
};

// The mount's nosuid, nodev and noexec: the backing's (russ, 2026-12-21:
// "yes we should mirror the backing's no-suid no-dev and no-exec"), and the
// ones mount(8) asked for besides ("the mount helper may apply mount's
// generic flags to make our mount stricter, yes."). And dcfs.context ("Ok to
// context= as the one approved setting, and refusing the other three."),
// given to the mount as a `context=` of its own: where SELinux is known not to
// be active the kernel would refuse the option as unknown at the mount, so it
// is refused here; where the active modules cannot be read (securityfs not
// mounted) the mount is tried, and a failure says so. Both are usage errors
// that leave nothing behind: nothing is made before this.
absl::StatusOr<MountChoice> ChooseMount(const FileDescriptor &source_fd,
                                        const HelperOptions &options) {
  MountChoice choice;
  ASSIGN_OR_RETURN(MountFlags backing_flags, SourceMountFlags(source_fd));
  absl::StatusOr<MountFlags> flags =
      ApplyRequest(backing_flags, options.mount_flags);
  if (!flags.ok()) return MarkUsageError(flags.status());
  choice.flags = *flags;
  absl::StatusOr<std::optional<ContextChoice>> context = ChooseContext(
      options.context, [] { return ReadProcFile(kActiveSecurityModules); });
  if (!context.ok()) return MarkUsageError(context.status());
  choice.context = *std::move(context);
  return choice;
}

// What PrepareDaemon opened and locked for RunDaemon.
struct PreparedDaemon {
  // SOURCE's own mount, held until the daemon exits.
  HeldSourceMount held_source;
  // The root of the clone of SOURCE's mount (CloneSource), which
  // every backing call goes through.
  FileDescriptor source_fd;
  // The same of CloneSourceNoAtime.
  FileDescriptor no_atime_fd;
  bool source_is_idmapped = false;
  StackDepth backing_stack_depth;
  // The nosuid, nodev and noexec of the dcfs mount.
  MountFlags mount_flags;
  // dcfs.context as the mount's data has it, and whether SELinux is active.
  std::optional<ContextChoice> context;
  InstanceLock instance_lock;
  std::unique_ptr<SqliteFilesAt> sqlite_files;
};

// The daemon's startup by path, before the mount (MountFuse): SOURCE, the cache
// database's directory and file, and the instance lock on it. The by-path
// calls of RunDaemon's startup are here and in the functions it calls
// (docs/rules/design/fds-never-paths.md, item 1), so that
// tools/repo_shape_fds_never_paths.txt can list this function and not
// RunDaemon, whose code after the mount resolves no path.
absl::StatusOr<PreparedDaemon> PrepareDaemon(const HelperArgs &args,
                                             const std::string &cache_db,
                                             const HelperOptions &options) {
  // The backing tree is reached through `source_fd`, the clone, alone from
  // here on: never through a path again, which is what makes mounting dcfs
  // back over SOURCE itself (a supported configuration) safe.
  ASSIGN_OR_RETURN(
      FileDescriptor opened,
      BackingOpenat(DirFd::Cwd(), args.source, O_RDONLY | O_DIRECTORY),
      _ << "SOURCE " << args.source);
  ASSIGN_OR_RETURN(SourceClones clones, CloneSourceToServe(opened),
                   _ << "SOURCE " << args.source);
  FileDescriptor source_fd = std::move(clones.serving);
  HeldSourceMount held_source(std::move(opened));
  RETURN_IF_ERROR(RefuseIfForcedReadOnly(held_source, args.source));
  // What Init() declares to the kernel for passthrough (F169). Every backing
  // file is opened by handle on the clone, so on SOURCE's superblock: its
  // depth is every backing file's.
  ASSIGN_OR_RETURN(StackDepth backing_stack_depth,
                   BackingStackDepth(held_source));
  ASSIGN_OR_RETURN(struct stat backing_root, BackingFstat(source_fd));
  ASSIGN_OR_RETURN(MountChoice choice, ChooseMount(source_fd, options));

  // The cache database holds metadata as sensitive as the backing tree's --
  // every cached name, attribute, xattr and symlink target, including those
  // of directories a reader cannot list -- so its directory must not be
  // readable by anyone but root. Create a missing one 0700; warn (but still
  // start) about an existing one that is group- or world-accessible. Done
  // with plain path-based calls, like the cache database's open just below:
  // this is the one place dcfs still deals in a path for something other
  // than SOURCE.
  {
    size_t slash = cache_db.find_last_of('/');
    if (slash != std::string::npos) {
      std::string parent = slash == 0 ? "/" : cache_db.substr(0, slash);
      absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), parent);
      if (!st.ok()) {
        if (StatusToErrno(st.status()) != ENOENT) {
          return absl::StatusBuilder(st.status())
                 << "cache database directory " << parent;
        }
        // Only root may read or search it (see above).
        constexpr mode_t kCacheDirMode = 0700;
        RETURN_IF_ERROR(BackingMkdirat(DirFd::Cwd(), parent, kCacheDirMode))
            << "creating cache database directory " << parent;
      } else if ((st->st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        LOG(WARNING) << "cache database directory " << parent
                     << " is group- or world-accessible (mode "
                     << absl::StrFormat("0%o", st->st_mode & ALLPERMS)
                     << "); it holds a cache as sensitive as the source and "
                        "should be readable only by root (mode 0700)";
      }
    }
  }

  // One daemon per cache database: the instance lock (dcfs/instance_lock.h).
  // The umount helper waits for the daemon's lock file instead
  // (dcfs/umount_helper.h).
  //
  // OpenHardenedCacheFile (see its own comment) both creates it 0600 (not
  // 0644: see the directory comment above) and refuses a hostile existing
  // one (a symlink, or a file some other user owns).
  ASSIGN_OR_RETURN(
      FileDescriptor cache_file,
      OpenHardenedCacheFile(cache_db, /*create=*/true, backing_root));
  ASSIGN_OR_RETURN(std::optional<InstanceLock> instance_lock,
                   InstanceLock::TryAcquire(std::move(cache_file)),
                   _ << "dcfs.cache_db=" << cache_db);
  if (!instance_lock.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db
           << " is in use by another dcfs process; two daemons cannot "
              "share one cache database";
  }

  // F1564: the database file is made and locked, and SQLite has not made
  // its -wal: a cache filesystem outside the crash contract is warned
  // about, and the start goes on (a check that cannot run says so). Read
  // from the locked descriptor itself.
  WarnIfOutsideCrashContract(instance_lock->file(), cache_db);

  // SQLite gives a -wal/-shm file it creates itself the main database
  // file's mode, but only when it creates them: one left over from a cache
  // database made before this check existed (or, as above, pre-created by
  // another user as a symlink or a file they own) needs the same hardening
  // as the main file, checked here -- before ConnectionFactory::Open()
  // below gives SQLite a chance to open it instead.
  for (std::string_view suffix : {"-wal", "-shm"}) {
    ASSIGN_OR_RETURN(FileDescriptor companion,
                     OpenHardenedCacheFile(absl::StrCat(cache_db, suffix),
                                           /*create=*/false, backing_root));
    // Nothing more to do with it than the check (and the possible fchmod)
    // OpenHardenedCacheFile just did: SQLite opens the real thing itself.
  }

  // SQLite reaches the database, its -wal and its -shm by their directory's
  // descriptor from here on, under the name it gives the directory, its
  // canonical path (dcfs/sqlite_files_at.h): after the mount it resolves no
  // path. cache_db is absolute (MakePathsAbsolute); the kernel's name for
  // the descriptor is the directory's canonical path, the one SQLite's
  // unixFullPathname makes (no realpath(3) in the daemon:
  // tools/banned_symbols.txt).
  ASSIGN_OR_RETURN(
      FileDescriptor cache_dir_fd,
      BackingOpenat(
          DirFd::Cwd(),
          cache_db.substr(0, std::max<size_t>(cache_db.find_last_of('/'), 1)),
          O_RDONLY | O_DIRECTORY),
      _ << "dcfs.cache_db=" << cache_db);
  ASSIGN_OR_RETURN(std::string cache_dir,
                   syscalls::readlink(ProcFdPath(cache_dir_fd)));
  ASSIGN_OR_RETURN(std::unique_ptr<SqliteFilesAt> sqlite_files,
                   SqliteFilesAt::Install(std::move(cache_dir_fd), cache_dir));

  return PreparedDaemon{.held_source = std::move(held_source),
                        .source_fd = std::move(source_fd),
                        .no_atime_fd = std::move(clones.no_atime),
                        .source_is_idmapped = clones.source_is_idmapped,
                        .backing_stack_depth = backing_stack_depth,
                        .mount_flags = choice.flags,
                        .context = std::move(choice.context),
                        .instance_lock = *std::move(instance_lock),
                        .sqlite_files = std::move(sqlite_files)};
}

// Row F1630: this run's FUSE connection, which may outlive the run (a
// program's open file or mapping on its dead mount keeps it), recorded
// durably for every later start to look at (LiveDeadConnections): its
// number, the minor of its mount's device ("0:N" in `mountinfo`'s line at
// `canonical`, the mount point as mountinfo names it: TopmostMountEntry).
// Returns the number. The row is this run's from then on: a dead connection
// of an earlier run never has a live run's number (bedrock/fusectl.h,
// ConnectionLives), and this run looks only at the ones its start found.
absl::StatusOr<uint32_t> RecordHeldMount(sqlite3::Connection &db,
                                         std::string_view mountinfo,
                                         std::string_view canonical) {
  std::optional<MountEntry> entry = TopmostMountEntry(mountinfo, canonical);
  uint32_t number = 0;
  std::pair<std::string_view, std::string_view> device =
      entry.has_value() ? absl::StrSplit(entry->device, ':')
                        : std::pair<std::string_view, std::string_view>();
  if (!entry.has_value() || entry->fstype != "fuse.dcfs" ||
      !absl::SimpleAtoi(device.second, &number)) {
    return FailedPreconditionErrorBuilder()
           << "no fuse.dcfs mount at " << canonical << " in mountinfo";
  }
  RETURN_IF_ERROR(db.Transaction([&] { return AddHeldMount(db, number); },
                                 sqlite3::Durability::kSync));
  return number;
}

// The cache's poison (docs/design.md, "Sync points"): if `db` holds a
// failure of the cache's storage (StorageFailure), closes it and renames
// `cache_db`, its -wal and its -shm aside to *.poisoned (RenameAside), so
// that the next start makes a fresh database rather than recover a WAL
// with a gap, and logs where they went or the rename that failed. Runs
// while the instance lock is held, so no other daemon has the files.
void DiscardIfPoisoned(sqlite3::Connection &db, std::string_view cache_db) {
  absl::Status failure = db.StorageFailure();
  if (failure.ok()) return;
  if (absl::Status closed = db.Close(); !closed.ok()) {
    LOG(ERROR) << "closing the poisoned cache database: " << closed;
  }
  // cache_db is absolute (MakePathsAbsolute), so it has a '/'.
  std::string_view name = cache_db.substr(cache_db.rfind('/') + 1);
  if (absl::Status renamed = SqliteFilesAt::RenameAside(name); !renamed.ok()) {
    LOG(ERROR) << "the cache database's storage failed (" << failure
               << "), and renaming " << cache_db
               << " and its -wal and -shm aside to *.poisoned failed: "
               << renamed << "; delete them before the next mount";
    return;
  }
  LOG(ERROR) << "the cache database's storage failed (" << failure
             << "), so its WAL may have a gap on disk that recovery stops at: "
                "dcfs discarded the cache, renaming it to "
             << cache_db << ".poisoned (and its -wal.poisoned and "
             << "-shm.poisoned), and stops; the next mount starts a fresh "
                "cache. Check the cache's disk";
}

// Has `loop` serve the sync timer, `timer`, which outlives its run, for `fs`
// (docs/rules/style/no-timers.md): without one the points come at requests
// alone, and one may wake a sleeping disk.
void AddSyncTimer(DirCacheFS &fs, SessionLoop &loop,
                  const absl::StatusOr<FileDescriptor> &timer) {
  LOG_IF(WARNING, !timer.ok()) << "no sync timer: " << timer.status();
  if (timer.ok()) {
    fs.UseSyncTimer([&fd = *timer](absl::Duration after) {
      absl::Status set = syscalls::timerfd_settime(fd, after);
      LOG_IF(WARNING, !set.ok()) << "the sync timer: " << set;
    });
    loop.AddOnReadable(*timer, [&fs, &loop, &fd = *timer] {
      LogIfFailed(syscalls::timerfd_read(fd),
                  "the sync timer's expirations are unread");
      fs.OnSyncTimer();
      loop.WorkIsLeft();
    });
  }
}

// Tells the waiting mount helper that dcfs serves. If it cannot, the status
// says what that costs: the helper waits for the daemon as long as it lives.
absl::Status TellTheWrapperItServes(StartupReporter &reporter) {
  absl::Status told = reporter.Ready();
  if (told.ok()) return told;
  return {
      told.code(),
      absl::StrCat("dcfs serves but could not tell the waiting mount "
                   "helper, which would wait as long as it does: ",
                   told.ToString(), "; the mount stays, dead, until umount")};
}

bool IsOnNfs(const RootIdentity &root) {
  return root.source.kind == SourceIdentity::Kind::kNfs;
}

// Whether SOURCE can be served, if it is on NFS: if not, what has to change for
// it to be. `root` is SOURCE's root.
absl::Status CheckNfs(const RootIdentity &identity,
                      const HeldSourceMount &source,
                      const FileDescriptor &root) {
  if (!IsOnNfs(identity)) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string options, SuperblockOptions(source));
  RETURN_IF_ERROR(RefuseMountOptions(options));
  RETURN_IF_ERROR(RefuseDirectoryDelegations(
      ReadProcFile(kDirectoryDelegationsFile),
      BackingFstatat(DirFd::Cwd(), kModulesDirectory).status()));
  RETURN_IF_ERROR(RefuseIdsByName(ReadProcFile(kNumericIdsFile)));
  return RefuseSquashedRoot(RemoveNobodysXattr(root));
}

// What dcfs keeps of the removed files of an NFS source, whose root is `root`,
// and of their hidden names: with a database beside `cache_db`'s, which
// outlives that one's deletion and is as sensitive.
absl::StatusOr<HiddenFiles> OpenHiddenFiles(std::string_view cache_db,
                                            const HeldSourceMount &source,
                                            const FileDescriptor &root,
                                            std::string_view boot_id) {
  ASSIGN_OR_RETURN(struct stat backing_root, BackingFstat(root));
  // cache_db is absolute (MakePathsAbsolute), so it has a '/'.
  size_t name = cache_db.rfind('/') + 1;
  std::string path = absl::StrCat(cache_db.substr(0, name),
                                  HiddenNameNotesFor(cache_db.substr(name)));
  RETURN_IF_ERROR(
      OpenHardenedCacheFile(path, /*create=*/true, backing_root).status());
  for (std::string_view suffix : {"-wal", "-shm"}) {
    RETURN_IF_ERROR(OpenHardenedCacheFile(absl::StrCat(path, suffix),
                                          /*create=*/false, backing_root)
                        .status());
  }
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = path}.Open());
  RETURN_IF_ERROR(SqliteFilesAt::Reaches(db));
  auto new_key = []() -> absl::StatusOr<HiddenNameKey> {
    HiddenNameKey key;
    RETURN_IF_ERROR(syscalls::getrandom(key.bytes));
    return key;
  };
  ASSIGN_OR_RETURN(HiddenNameNotes notes,
                   HiddenNameNotes::Open(std::move(db), new_key), _ << path);
  ASSIGN_OR_RETURN(FileDescriptor mountstats, OpenMountStats(source));
  ASSIGN_OR_RETURN(SillyRenames silly_renames,
                   SillyRenames::Make(std::move(mountstats)));
  return HiddenFiles(std::move(notes), boot_id, std::move(silly_renames));
}

// Adds to `connections` those of earlier runs of this boot that hid a file and
// still live: a cache made anew since does not know them, and their programs
// may have the files.
absl::Status AddConnectionsOfHiddenFiles(
    HiddenFiles &hidden_files, std::string_view boot_id,
    const FileDescriptor &fusectl, std::vector<DeadConnection> &connections) {
  ASSIGN_OR_RETURN(std::vector<NotedDirectory> noted,
                   hidden_files.Directories());
  absl::btree_set<uint32_t> numbers;
  for (const NotedDirectory &directory : noted) {
    if (directory.boot_id == boot_id) numbers.insert(directory.connection);
  }
  for (const DeadConnection &known : connections) numbers.erase(known.number);
  absl::c_move(
      LookAtHeldMounts(std::vector(numbers.begin(), numbers.end()), fusectl)
          .live,
      std::back_inserter(connections));
  return absl::OkStatus();
}

// The above for the Context of a SOURCE on NFS, whose root is `root`.
absl::Status PrepareHiddenFiles(Context &ctx, const RootIdentity &identity,
                                std::string_view cache_db,
                                const HeldSourceMount &source,
                                const FileDescriptor &root,
                                std::string_view boot_id,
                                const FileDescriptor &fusectl,
                                std::vector<DeadConnection> &connections) {
  if (!IsOnNfs(identity)) return absl::OkStatus();
  ASSIGN_OR_RETURN(ctx.hidden_files,
                   OpenHiddenFiles(cache_db, source, root, boot_id));
  return AddConnectionsOfHiddenFiles(*ctx.hidden_files, boot_id, fusectl,
                                     connections);
}

// The daemon: everything after the wrapper has parsed and forked. Returns
// the exit status of a clean run, or why dcfs did not start or failed.
absl::StatusOr<int> RunDaemon(const MountRequest &request) {
  const HelperArgs &args = request.args;
  const HelperOptions &options = request.options;
  if (!options.cache_db.has_value()) {
    return MarkUsageError(InvalidArgumentErrorBuilder()
                          << "dcfs.cache_db is required (the cache "
                             "database's path)");
  }
  const std::string cache_db = *options.cache_db;
  const char *mountpoint = args.mountpoint.c_str();
  // The mount options dcfs asks the kernel for: the kernel checks the
  // permissions from the attributes dcfs reports, and every user may reach
  // the mount (docs/design.md, "Why allow_other is always on").
  std::vector<std::string> mount_options = {std::string(kDefaultPermissions),
                                            std::string(kAllowOther)};
  LOG(INFO) << "dcfs " << kVersion << " starting: source=" << args.spec
            << " cache_db=" << cache_db << " mountpoint=" << mountpoint
            << " mount_options=" << absl::StrJoin(mount_options, ",")
            << " foreground=" << options.foreground;

  // Held for the whole run and never unmounted: the descriptor's close at
  // exit drops the detached mount (bedrock/fusectl.h). Made first, so that a
  // start that cannot make it leaves nothing (russ, 2026-12-19, row F1630:
  // "We should fail to start if fusectl is not mounted").
  ASSIGN_OR_RETURN(FileDescriptor fusectl, MountFusectl());
  ASSIGN_OR_RETURN(PreparedDaemon prepared,
                   PrepareDaemon(args, cache_db, options));
  // Held while the daemon runs: an umount of SOURCE's own mount then fails
  // with EBUSY, which the clone alone would not make it
  // (kernel_facts_clone_test.cc, C5).
  HeldSourceMount held_source = std::move(prepared.held_source);
  FileDescriptor source_fd = std::move(prepared.source_fd);
  MountFlags mount_flags = prepared.mount_flags;
  std::optional<ContextChoice> context = std::move(prepared.context);
  StackDepth backing_stack_depth = prepared.backing_stack_depth;
  InstanceLock instance_lock = std::move(prepared.instance_lock);
  // Outlives `db`, declared after it.
  std::unique_ptr<SqliteFilesAt> sqlite_files =
      std::move(prepared.sqlite_files);

  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = cache_db}.Open());
  // A start that is refused changes nothing of a crashed cache.
  RETURN_IF_ERROR(db.LeaveWalAsFound());
  // On every return from here on, a failed fsync of the WAL
  // discards the cache, before `instance_lock` (declared before `db`) is
  // let go; the serving path's end invokes it at its place in the order.
  absl::Cleanup discard_if_poisoned = [&db, &cache_db] {
    DiscardIfPoisoned(db, cache_db);
  };
  RETURN_IF_ERROR(SqliteFilesAt::Reaches(db));
  MountFds mounts;
  // What only looks at the source does it through this one.
  const FileDescriptor &look_through = mounts.SetNoAtime(
      std::move(prepared.no_atime_fd), prepared.source_is_idmapped);
  constexpr size_t kSeedBytes = 32;
  std::array<uint8_t, kSeedBytes> seed = {};
  RETURN_IF_ERROR(syscalls::getrandom(seed));
  absl::BitGen bitgen(std::seed_seq(seed.begin(), seed.end()));
  Context ctx{.db = db, .mounts = mounts, .rng = bitgen};
  // Observes nothing, except in the testonly checking and recording builds
  // (see dcfs/protocol_events.h).
  Observe(ctx, &MainProtocolEvents());
  // The kernel's writeback settings, which the sync points follow
  // (docs/rules/design/dirty-row-no-sooner.md), read now and again whenever
  // one changes (the session loop serves the watch).
  ASSIGN_OR_RETURN(WritebackWatch writeback,
                   WritebackWatch::Open(ctx.writeback));

  ctx.mountpoints.names.insert(options.mountpoints.begin(),
                               options.mountpoints.end());
  ASSIGN_OR_RETURN(RootIdentity root, ProbeRoot(ctx, source_fd));
  RETURN_IF_ERROR(CheckNfs(root, held_source, source_fd));
  ASSIGN_OR_RETURN(auto mountpoints_on_backing,
                   CheckMountpointsOnBacking(ctx.filesystem, source_fd,
                                             options.mountpoints));
  ASSIGN_OR_RETURN(std::string boot_id, ReadBootId());
  // Which instance of the backing filesystem this run serves: SOURCE's own
  // mount, held for the run.
  ASSIGN_OR_RETURN(uint64_t mount_id, SourceMountId(held_source));
  auto look_at =
      std::bind_front(LookAtObject, std::ref(ctx), std::cref(look_through));
  auto may_start_cold = [&](std::string_view why) {
    return RefuseColdStartOverLiveMount(db, cache_db, fusectl, why);
  };
  RETURN_IF_ERROR(Migrate(db, root,
                          {.boot_id = boot_id,
                           .mount_id = mount_id,
                           .look_at = look_at,
                           .may_start_cold = may_start_cold}));
  // Row F1630 (option 1): while a FUSE connection of an earlier run lives,
  // the files open when that run ended stay unknown (StartRun keeps them,
  // Context::dead_held), until DirCacheFS sees every such connection gone.
  ASSIGN_OR_RETURN(std::vector<DeadConnection> dead_connections,
                   LiveDeadConnections(db, fusectl));
  RETURN_IF_ERROR(PrepareHiddenFiles(ctx, root, cache_db, held_source,
                                     source_fd, boot_id, fusectl,
                                     dead_connections));
  RETURN_IF_ERROR(Startup(ctx, std::move(source_fd), boot_id, mount_id,
                          /*dead_connection_lives=*/!dead_connections.empty()));
  RETURN_IF_ERROR(NoteMountpointsInCache(ctx, mountpoints_on_backing));

  DirCacheFS::Options opts{
      // default_permissions and allow_other; Init() checks the first is
      // there.
      .mount_options = mount_options,
      .backing_stack_depth = backing_stack_depth,
      // A copy: it shares the one descriptor.
      .proc_dir = request.dirs.proc,
  };

  // The FUSE device, opened by the mount (MountFuse) and declared before
  // `fs`, which is given it (set_device), so that it outlives it.
  FileDescriptor device;
  // From the time that the start counts the rows' ages from (Startup).
  DirCacheFS fs(ctx, opts, ctx.dirty.moved_at);
  fs.KeepForDeadConnections(std::move(dead_connections), fusectl);
  // The mount's data (fusewire/fuse_mount.h): dcfs's own options, then
  // dcfs.context's label. What the kernel shows for the mount (mountinfo,
  // df, findmnt) is the spec as written, with the type fuse.dcfs.
  std::vector<std::string> fuse_options = opts.mount_options;
  if (context.has_value()) fuse_options.push_back(context->option);

  // The handlers serve the start and the shutdown: a signal ends the wait
  // for an earlier daemon's lock (LockOldFile's flock fails with EINTR once
  // the handler has run: no SA_RESTART), and one that comes after the loop
  // is merely marked. While the loop runs, those given a handler are
  // blocked and read from its signalfd instead (SessionLoop::Run); after it
  // they are blocked to the exit. Put back to SIG_DFL then, or when a start
  // that fails before it returns.
  TerminationFlag termination;
  std::optional<TerminationSignals> handlers =
      TerminationSignals::Install(termination);

  // Until the INIT is answered, the last ERROR is why a refused one failed.
  std::optional<LastErrorSink> last_error;
  last_error.emplace();
  // How mountinfo will name the mount point, taken now: once the mount is
  // there, resolving the path would ask this daemon, which is not serving yet.
  absl::StatusOr<std::string> canonical = CanonicalMountpoint(mountpoint);
  if (!canonical.ok()) {
    return canonical.status();
  }
  // Everything of the umount helper's lock file that can fail, before the
  // mount (russ, 2026-12-11, "Option 1": a failed start leaves nothing): the
  // lock file, locked, under a name of its own. After the mount it only gets
  // the device's name (PublishDaemonFiles). Removed on any return before
  // that.
  absl::StatusOr<PendingDaemonFiles> pending =
      PrepareDaemonFiles(std::move(request.dirs.lock_dir));
  if (!pending.ok()) return pending.status();
  // The mount (a failure mounts nothing: MountFuse).
  absl::StatusOr<FileDescriptor> mounted = MountFuse(
      args.spec, mountpoint, MountFlagWord(mount_flags, options.read_only),
      fuse_options, context);
  if (!mounted.ok()) return mounted.status();
  device = *std::move(mounted);
  // dcfs never unmounts itself (russ, 2026-12-11: "Yes, on a signal just
  // leave a dead mount."): the administrator's umount ends a mount. The
  // session's end is the connection's (AbortConnection) and the device's
  // close. Before the loop serves: no INIT was answered, so no Destroy is
  // due.
  auto end_session = [&] {
    AbortConnection(device, request.dirs.dev_null);
    handlers.reset();
    CloseDevice(device);
  };
  // The lock file whose flock the umount helper waits for, given the
  // device's name (dcfs/umount_helper.h). What can fail here, all before the
  // file is at the name, leaves the mount dead, as a refused FUSE_INIT does:
  // a procfs read or a rename that runs out of memory, a signal while it
  // waits for an earlier daemon of the device number. `pending` removes its
  // file on any failure; the device's name is another daemon's.
  absl::StatusOr<std::string> mountinfo =
      ReadMountinfoAt(request.dirs.proc.fd());
  absl::StatusOr<DaemonLock> daemon_lock =
      mountinfo.ok()
          ? PublishDaemonFiles(*std::move(pending), *mountinfo, *canonical)
          : absl::StatusOr<DaemonLock>(mountinfo.status());
  if (!daemon_lock.ok()) {
    end_session();
    LOG(ERROR) << "the mount at " << *canonical
               << " is left, dead, for umount: dcfs could not start serving it";
    return daemon_lock.status();
  }

  absl::StatusOr<uint32_t> held = RecordHeldMount(db, *mountinfo, *canonical);
  if (!held.ok()) {
    end_session();
    LOG(ERROR) << "the mount at " << *canonical
               << " is left, dead, for umount: dcfs could not record it";
    return held.status();
  }
  // From here a dead connection that shows this run's number has gone.
  fs.NoteOwnConnection(*held);
  // Asked once of the live mount here, before the loop serves, for the stop.
  SuperblockProbe superblock = SuperblockProbe::Of(*held);

  // The session loop, draining /dev/fuse at an interruption point so that a
  // request sees its own FUSE_INTERRUPT (fusewire/session_loop.h). The wrapper
  // waiting for this daemon is told when the kernel's FUSE_INIT has been
  // answered: from then on dcfs is serving.
  // dcfs reads the device, decodes and serves every message, and writes
  // the replies (fusewire/session_loop.h). The device's descriptor, held here,
  // also registers passthrough backing files.
  fs.set_device(device);
  DeviceMessageSource messages(device);
  DeviceReplySink replies(device);
  FuseDispatch dispatch(fs);
  SessionLoop loop(messages, ctx.request_unique, replies, dispatch,
                   termination);
  // The wrapper is told that dcfs serves; if it cannot be, the loop ends
  // right after the INIT's message (SetOnInit).
  loop.SetOnInit([&request, &last_error] {
    last_error.reset();
    return TellTheWrapperItServes(request.reporter);
  });
  // The start's last write (this run's connection) comes after Startup's
  // full check: the check again, on the state the first request sees (the
  // checking build's observers; the cost counter publishes there, so no
  // op's window counts it).
  ctx.events->CheckRunStarted(ctx);
  // A dead connection's going only wakes the loop; the end check below
  // looks (CheckDeadConnections).
  loop.AddOnReadable(fs.DeadConnectionEvents(),
                     [&fs] { fs.OnDeadConnectionEvents(); });
  absl::StatusOr<FileDescriptor> timer = syscalls::timerfd_create();
  AddSyncTimer(fs, loop, timer);
  // A setting that cannot be read keeps its last value: the sync points
  // then follow the kernel less closely, which costs spin-ups, not
  // correctness (formal/durability.tla holds whatever the values are).
  loop.AddOnReadable(writeback.Changes(), [&writeback] {
    absl::Status read = writeback.OnChanges();
    LOG_IF(WARNING, !read.ok())
        << "reading the kernel's writeback settings: " << read;
  });
  // A failed fsync of the cache's WAL, in any request or
  // callback, ends the loop with that failure before it serves anything
  // else (formal/durability.tla's `poisoned`).
  // And at each of the loop's wake-ups, between requests, whether the dead
  // connections of earlier runs are gone yet (row F1630: no timer, the
  // wake-ups are the requests and the watch above), before the failure is
  // read: their late close commits.
  loop.SetEndCheck([&fs] {
    fs.CheckDeadConnections();
    return fs.CacheFailure();
  });
  ctx.interrupts = &loop;
  ctx.kernel_cache = &loop;
  absl::Status served = loop.Run();
  ctx.interrupts = &NoInterrupts();
  ctx.kernel_cache = &NoKernelCache();

  // Shutdown order matters: the connection ends first, so that nothing can
  // send a request any more (a caller of the mount gets ENOTCONN), then the
  // session (DirCacheFS::Destroy, which keeps the open files' holds), and only
  // after that the WAL is checkpointed, the shutdown marked clean and the
  // cache database closed: nothing should still be able to write to it once
  // we start closing it. The backing filesystem is not synced (FinishRun).
  // The mount stays, dead, until umount: said at INFO after a signal, and at
  // ERROR if dcfs never served it (its INIT unanswered). A poisoned cache
  // gets no clean shutdown (DiscardIfPoisoned).
  fs.EndPassthrough();
  AbortConnection(device, request.dirs.dev_null);
  // Blocked from here to the exit, so that no termination signal ends dcfs, or
  // interrupts a call, before the clean-shutdown mark (row F3201; the
  // reasoning is in docs/design.md). One that came since Run gave the mask
  // back ran the handler, whose flag nothing reads. The handlers stay until
  // RunDaemon returns for SIGPIPE's sake: it is not blocked, and its default
  // action would end the stop at a log line whose reader is gone.
  // pthread_sigmask(3) cannot fail here (EINVAL and EFAULT only); if it did,
  // the stop would run as it does without the block.
  LogIfFailed(syscalls::pthread_sigmask(SIG_BLOCK, termination.signals()),
              "a signal in the shutdown can end dcfs before it is clean");
  // Whether the mount itself is gone, or only its connection
  // (dcfs/superblock_probe.h): asked only once the device said ENODEV. After
  // a signal the mount is there.
  bool superblock_gone = loop.DeviceGone() && superblock.Gone();
  if (superblock_gone) fs.NoteMountGone();
  CloseDevice(device);
  bool mount_gone = SayHowTheMountIsLeft(request.dirs.proc.fd(), *canonical,
                                         daemon_lock->device,
                                         /*served=*/!last_error.has_value());
  // DirCacheFS::Destroy, if the INIT was answered. As late as the stop can,
  // right before the checkpoint: it asks once of each file whether a program
  // still has it (EndOpensNoProgramHas), and the connection's end woke the
  // ones waiting in a close(2) for their FLUSH, which let go of theirs only
  // then.
  loop.Finish();

  if (db.StorageFailure().ok()) {
    absl::Status finish_status =
        FinishRun(ctx, superblock_gone ? std::optional(*held) : std::nullopt);
    if (!finish_status.ok()) {
      LOG(WARNING) << "clean shutdown incomplete, the next start will "
                      "recover the dirty set: "
                   << finish_status;
    }
  }
  // FinishRun's own fsyncs (its checkpoint, its kSync commit) may have
  // failed too: read after it.
  absl::Status poisoned = db.StorageFailure();
  std::move(discard_if_poisoned).Invoke();
  absl::Status close_status = db.Close();
  if (!close_status.ok()) {
    LOG(ERROR) << "closing cache database: " << close_status;
  }
  // The lock file's name, then the instance lock, in this process's own
  // code after the database's close, before the exit lets go of the lock
  // file's flock: the helper's return after an orderly exit finds the
  // database free (formal/instance.tla, HelperReturnedMeansFree; an earlier
  // return destroys `db` before `instance_lock`). The name only once the
  // mount is gone: a dead mount's daemon leaves it, as a killed daemon does,
  // for an unmount of the dead mount to wait on (StopLeaveFiles).
  if (mount_gone) RemoveDaemonFiles(*daemon_lock);
  if (absl::Status unlocked = std::move(instance_lock).Release();
      !unlocked.ok()) {
    LOG(ERROR) << "letting go of the instance lock: " << unlocked;
  }

  // A chain of failed Status out of main(), no exit call.
  RETURN_IF_ERROR(poisoned)
      << "the cache was discarded after its storage failed";
  return DaemonOutcome(served, last_error.has_value() ? last_error->text : "");
}

// Why dcfs refuses to run as anyone but root (README, "Why root"; decision
// 12): each of these needs a privilege no user has.
absl::Status RequireRoot(std::string_view program) {
  if (syscalls::getuid() == 0) return absl::OkStatus();
  return MarkUsageError(
      PermissionDeniedErrorBuilder()
      << program
      << " must run as root (fstab's user option does not "
         "work): FUSE passthrough needs CAP_SYS_ADMIN, open_by_handle_at needs "
         "CAP_DAC_READ_SEARCH, and acting with each caller's credentials "
         "needs setfsuid, setfsgid and setgroups");
}

// Root of the host, not of a user namespace: the root of a child user
// namespace passes RequireRoot, but the capabilities dcfs and its callers'
// /proc entries show count only in their own namespace, while the kernel
// asks for them in the init one (open_by_handle_at's CAP_DAC_READ_SEARCH,
// and the capable(CAP_FSETID) of a write's privilege removal that
// FuseRequest::CallerHasCapFsetid vouches for).
absl::Status RequireInitUserNamespace(std::string_view program) {
  ASSIGN_OR_RETURN(bool init, InInitUserNamespace());
  if (init) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << program
         << " must run in the init user namespace: the capabilities of "
            "root in another one do not count where the kernel asks for "
            "them (open_by_handle_at's CAP_DAC_READ_SEARCH, a writer's "
            "CAP_FSETID)";
}

// A start that failed before the daemon's own report: logged, and the exit
// status of its error.
int FailedStart(const absl::Status &status) {
  LOG(ERROR) << status;
  return ExitStatusFor(status);
}

// What a mount needs of whoever runs the helper, in order: root, of the
// host, with the privileges FUSE passthrough and the handles need.
absl::Status RequireHelperPrivileges() {
  RETURN_IF_ERROR(RequireRoot(kMountHelperName));
  RETURN_IF_ERROR(RequireInitUserNamespace(kMountHelperName));
  return RequireFullPrivileges(kMountHelperName);
}

// The Abseil flags the mount line set (dcfs.v=2, ...), applied in order.
absl::Status ApplyFlagOptions(const HelperOptions &options) {
  for (const auto &[name, value] : options.flags) {
    RETURN_IF_ERROR(ApplyFlagOption(name, value));
  }
  return absl::OkStatus();
}

// A mount point that is not a directory (a file mount point is refused,
// decision 9).
absl::Status RequireDirectoryMountpoint(const HelperArgs &args) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::Cwd(), args.mountpoint);
  if (!st.ok()) {
    return absl::StatusBuilder(st.status()) << "MOUNTPOINT " << args.mountpoint;
  }
  if (!S_ISDIR(st->st_mode)) {
    return MarkUsageError(
        InvalidArgumentErrorBuilder()
        << "MOUNTPOINT " << args.mountpoint
        << " is not a directory: a file cannot be a dcfs mount point");
  }
  return absl::OkStatus();
}

// Whether the request can be served, in the order of what it asks for: its
// options, who runs it, the unsupported -N, the flags, then (a first mount
// only) the absolute paths and the mount point.
absl::Status CheckMountRequest(HelperArgs &args,
                               absl::StatusOr<HelperOptions> &options) {
  RETURN_IF_ERROR(options.status());
  RETURN_IF_ERROR(RequireHelperPrivileges());
  if (args.mount_namespace.has_value()) {
    return MarkUsageError(UnimplementedErrorBuilder()
                          << "Option -N is not supported");
  }
  RETURN_IF_ERROR(ApplyFlagOptions(*options));
  if (options->remount) return absl::OkStatus();
  RETURN_IF_ERROR(MakePathsAbsolute(args, *options));
  return RequireDirectoryMountpoint(args);
}

// A remount: libmount merges fstab's options into it; the underlying mount
// is not reachable from here, so those are what the line always said.
int RemountMain(const HelperArgs &args, const HelperOptions &options) {
  if (std::vector<std::string> ignored = UnhonoredNativeOptions(options);
      !ignored.empty()) {
    LOG(WARNING) << "a remount of dcfs changes only the dcfs mount "
                    "(dcfs.ro); ignoring the underlying mount's options "
                 << absl::StrJoin(ignored, ", ");
  }
  absl::Status remounted = RemountDcfs(args.mountpoint, options.read_only);
  if (!remounted.ok()) LOG(ERROR) << remounted;
  return remounted.ok() ? 0 : ExitStatusFor(remounted);
}

// The daemon's log while it lives: syslog alone (its stderr is /dev/null),
// and the one knob, the stderr threshold, governs it; a foreground dcfs logs
// to stderr, and this does nothing.
class DaemonLog {
 public:
  DaemonLog(StartupReporter &reporter, bool foreground) {
    if (foreground) return;
    sink_.emplace(absl::StderrThreshold());
    if (!sink_->unreachable().ok()) {
      // Through the waiting wrapper, on mount(8)'s stderr: the daemon's own
      // stderr is /dev/null (DetachDaemon), and its log is what is lost.
      reporter.Warn(absl::StrCat("the daemon's log is lost: ",
                                 sink_->unreachable().ToString()));
    }
    absl::SetStderrThreshold(absl::LogSeverityAtLeast::kInfinity);
    absl::AddLogSink(&*sink_);
  }
  DaemonLog(const DaemonLog &) = delete;
  DaemonLog &operator=(const DaemonLog &) = delete;
  DaemonLog(DaemonLog &&) = delete;
  DaemonLog &operator=(DaemonLog &&) = delete;
  ~DaemonLog() {
    if (sink_.has_value()) absl::RemoveLogSink(&*sink_);
  }

 private:
  std::optional<SyslogSink> sink_;
};

// The reporter of the daemon: forked first, before the database, the mount
// or any thread, the daemon being the child and this process waiting for its
// report and exiting with it. Returns in the daemon only; a foreground dcfs
// forks nothing and reports to nobody.
absl::StatusOr<StartupReporter> ReporterOfTheDaemon(
    const HelperOptions &options) {
  if (options.foreground) return StartupReporter();
  return ForkDaemon();
}

// A first mount: the daemon, which serves until the mount is gone.
int DaemonMain(const HelperArgs &args, const HelperOptions &options) {
  absl::StatusOr<StartupReporter> forked = ReporterOfTheDaemon(options);
  if (!forked.ok()) return FailedStart(forked.status());
  StartupReporter reporter = *std::move(forked);
  DaemonLog log(reporter, options.foreground);
  absl::StatusOr<DaemonDirs> dirs = OpenDaemonDirs();
  absl::StatusOr<int> ran = dirs.ok() ? RunDaemon({.args = args,
                                                   .options = options,
                                                   .reporter = reporter,
                                                   .dirs = *dirs})
                                      : absl::StatusOr<int>(dirs.status());
  if (ran.ok()) return *ran;
  if (reporter.pending()) {
    // Not started: the waiting wrapper prints it and exits with its status.
    reporter.Fail(ran.status());
  } else {
    LOG(ERROR) << ran.status();
  }
  return ExitStatusFor(ran.status());
}

// The wrapper: `mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] [-o OPTIONS]`.
// `words` are what follows its name. Returns its exit status.
int MountHelperMain(std::span<const std::string> words) {
  absl::StatusOr<HelperArgs> args = ParseHelperArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status() << "; usage: mount.dcfs SOURCE MOUNTPOINT "
               << "[-sfnv] [-N ns] [-o OPTIONS]";
    return 1;
  }
  if (args->version) {
    absl::PrintF("mount.dcfs (dcfs %s)\n", kVersion);
    return 0;
  }
  absl::StatusOr<HelperOptions> options = SplitHelperOptions(args->options);
  absl::Status checked = CheckMountRequest(*args, options);
  if (!checked.ok()) return FailedStart(checked);
  if (args->fake) return 0;
  if (options->remount) return RemountMain(*args, *options);
  return DaemonMain(*args, *options);
}

// umount.fuse.dcfs and umount.fuse: `umount.fuse.dcfs TARGET [OPTIONS]`, as
// umount(8) runs it. Unmounts (umount -i, with the options) and waits for the
// daemon of a dcfs mount (dcfs/umount_helper.h). `words` are what follows its
// name. Returns umount(8)'s exit status, or 1 for a usage mistake.
int UmountHelperMain(std::span<const std::string> words) {
  absl::StatusOr<UmountArgs> args = ParseUmountArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status()
               << "; usage: umount.fuse.dcfs MOUNTPOINT [-v] [OPTIONS] (-v: "
                  "say what it unmounts and waits for)";
    return 1;
  }
  // Silent on success, as umount(8) is: WARNING and above, as the daemon's
  // default. -v shows its INFO lines too, which start with the program's name
  // as umount(8)'s do, so without Abseil's prefix.
  absl::SetStderrThreshold(args->verbose ? absl::LogSeverityAtLeast::kInfo
                                         : absl::LogSeverityAtLeast::kWarning);
  if (args->verbose) absl::EnableLogPrefix(false);
  if (args->version) {
    absl::PrintF("umount.fuse.dcfs (dcfs %s)\n", kVersion);
    return 0;
  }
  absl::Status done = UmountAndWait(*args);
  if (done.ok()) return 0;
  // umount(8) said why on the terminal itself: its failure has no message.
  if (done != NativeMountError(ExitStatusFor(done), "")) LOG(ERROR) << done;
  return ExitStatusFor(done);
}

// The plain `dcfs` binary: --help and --version, and a pointer to the
// wrapper (decision 8: dcfs is mounted as mount.dcfs; there is no --source).
int PlainMain(int argc, char *argv[]) {
  absl::SetProgramUsageMessage(
      "dcfs is started by mount(8) as mount.dcfs: mount -t dcfs -o "
      "dcfs.cache_db=PATH SOURCE MOUNTPOINT (see README)");
  std::vector<char *> args = absl::ParseCommandLine(argc, argv);
  absl::Status usage = UsageError(
      "dcfs mounts through its mount.dcfs name: run mount.dcfs SOURCE "
      "MOUNTPOINT -o OPTIONS, or mount -t dcfs");
  LOG(ERROR) << usage << (args.size() > 1 ? " (arguments ignored)" : "");
  return 1;
}

// `args` is `argv`, its strings copied. It holds the program's name at least:
// execve(2) puts an empty one there for a caller that gives none
// (fs/exec.c:do_execveat_common, Linux v6.12 and v7.3-rc7).
int Main(int argc, char *argv[], std::span<const std::string> args) {
  // argv[0] dispatch (decision 5): mount(8) runs mount.dcfs, umount(8)
  // umount.fuse.dcfs (or umount.fuse, for every FUSE mount: dcfs/mount_dcfs.h).
  const std::string_view program = args.front();
  std::span<const std::string> words = args.subspan(1);
  const size_t slash = program.rfind('/');
  const std::string_view name =
      slash == std::string_view::npos ? program : program.substr(slash + 1);
  // The umount helpers first, before any process setup: they run for other
  // users and other filesystems' unmounts (as umount.fuse), whose child
  // `umount -i` must see the umask it was run with, and a user who unmounts
  // their sshfs must not get a dcfs warning about a file limit.
  if (IsUmountHelperName(name)) {
    absl::InitializeLog();
    return UmountHelperMain(words);
  }
  // fsck.dcfs, run by fsck(8) and systemd-fsck before a mount (step 15.5):
  // the same, a helper that takes no part in the daemon's setup.
  if (IsFsckHelperName(name)) {
    absl::InitializeLog();
    return FsckMain(words);
  }
  // The backing create(2)-family syscalls (backing.h's MkdirAt/MknodAt/
  // CreateAt) run with the caller's umask, switched to around each one
  // (AsCaller; the kernel sends it with the request, see
  // FUSE_DONT_MASK in DirCacheFS::Init). The daemon's own umask is set
  // to 0 so that whatever it inherited from its launching shell (typically
  // 022) can never alter a mode on the backing filesystem -- found via
  // pjdfstest before the per-request umask existed (open/02.t, open/03.t:
  // `open(..., 0642)` landing as 0640 on the backing file).
  syscalls::umask(0);
  InstallFlagsUsageConfig();
  // WARNING and above go to stderr by default (Abseil's own default is
  // ERROR), so that e.g. out-of-band changes to the backing filesystem
  // (ReconcileAttrs) are visible in the daemon's log. Set before
  // the options are applied, so an explicit dcfs.stderrthreshold wins.
  absl::SetStderrThreshold(absl::LogSeverityAtLeast::kWarning);
  absl::InitializeLog();
  RaiseFileLimit();
  if (IsMountHelperName(name)) return MountHelperMain(words);
  return PlainMain(argc, argv);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *argv[]) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  return dcfs::Main(argc, argv,
                    std::vector<std::string>(args.begin(), args.end()));
}
