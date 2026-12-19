// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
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
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "dcfs/absolute_paths.h"
#include "dcfs/backing.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/cache_fs_regime.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/dead_holders.h"
#include "dcfs/device_id.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/file_handle.h"
#include "dcfs/fsck.h"
#include "dcfs/fuse_ops.h"
#include "dcfs/instance_lock.h"
#include "dcfs/interrupts.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_options.h"
#include "dcfs/mounts_below.h"
#include "dcfs/proc_status.h"
#include "dcfs/protocol_events.h"
#include "dcfs/remount.h"
#include "dcfs/session_loop.h"
#include "dcfs/sqlite.h"
#include "dcfs/sqlite_files_at.h"
#include "dcfs/startup_channel.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/syslog_sink.h"
#include "dcfs/umount_helper.h"
#include "dcfs/version.h"
#include "fuse_lowlevel.h"
#include "fuse_opt.h"

ABSL_FLAG(double, attr_timeout_sec, 3600,
          "How long the kernel may cache an inode's attributes.");
ABSL_FLAG(double, entry_timeout_sec, 3600,
          "How long the kernel may cache a directory entry (lookup result).");
ABSL_FLAG(double, sync_interval_sec, 5,
          "The first request after this many seconds since the last sync "
          "point runs a new one: while mutations have left cache entries "
          "dirty (see README \"Crash robustness\"), it syncfs()es the backing "
          "filesystems and marks them clean; then, if anything was cached "
          "since the cache was last made durable, it fsyncs the cache "
          "database's WAL. Bounds how much is re-read after a power loss or "
          "crash.");

namespace dcfs {
namespace {

// A command-line mistake of the plain `dcfs` binary (everything else is
// started as mount.dcfs): the usage message, then the error.
absl::Status UsageError(std::string_view message) {
  std::cerr << absl::ProgramUsageMessage() << "\n";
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

// The kernel's random per-boot UUID, so StartRun can tell a machine crash
// (a new boot id) from a daemon crash in its log. Read by path: startup is
// the one time dcfs uses paths.
absl::StatusOr<std::string> ReadBootId() {
  return ReadProcValue("/proc/sys/kernel/random/boot_id");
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

// Abseil's --help lists only flags defined in files it calls "main" files,
// by default those named after the program (dcfs.cc); our flags live in
// dcfs/*.cc, so under the installed name `dcfs` none would match. Claim
// every file under a dcfs/ directory instead.
bool IsDcfsFlagFile(std::string_view filename) {
  return absl::StartsWith(filename, "dcfs/") ||
         absl::StrContains(filename, "/dcfs/");
}

void InstallFlagsUsageConfig() {
  absl::FlagsUsageConfig config;
  config.contains_help_flags = IsDcfsFlagFile;
  config.contains_helpshort_flags = IsDcfsFlagFile;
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
// once instead of waiting. fuse_session_destroy runs DirCacheFS::Destroy
// before it closes /dev/fuse (libfuse 3.18.2, lib/fuse_lowlevel.c), so
// /dev/null is dup2'd onto fuse_session_fd first. That closes the device's only
// descriptor (no clone_fd: SessionLoop is single-threaded; no io_uring: Init
// unsets FUSE_CAP_OVER_IO_URING; the kernel holds none past the mount), and
// its release aborts the connection (Linux 7.3-rc7,
// fs/fuse/dev.c:fuse_dev_release). libfuse later closes the /dev/null.
void AbortConnection(fuse_session *session, const FileDescriptor &dev_null) {
  if (absl::Status replaced =
          syscalls::dup2(dev_null, fuse_session_fd(session));
      !replaced.ok()) {
    LOG(WARNING) << "could not close /dev/fuse before the session's end: "
                 << replaced;
  }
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

// The text of the last ERROR logged while it lives: DirCacheFS::Init logs
// why it refuses the kernel's FUSE_INIT (libfuse gives it no way to say so),
// and the wrapper should print that, not just "fuse_session_loop: -71".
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

// What PrepareDaemon opened and locked for RunDaemon.
struct PreparedDaemon {
  // SOURCE's own mount, held until the daemon exits.
  HeldSourceMount held_source;
  // The root of the clone of SOURCE's mount (CloneSource), which
  // every backing call goes through.
  FileDescriptor source_fd;
  StackDepth backing_stack_depth;
  InstanceLock instance_lock;
  std::unique_ptr<SqliteFilesAt> sqlite_files;
};

// The daemon's startup by path, before fuse_session_mount: SOURCE, the cache
// database's directory and file, and the instance lock on it. The by-path
// calls of RunDaemon's startup are here and in the functions it calls
// (docs/rules/design/fds-never-paths.md, item 1), so that
// tools/repo_shape_fds_never_paths.txt can list this function and not
// RunDaemon, whose code after the mount resolves no path.
absl::StatusOr<PreparedDaemon> PrepareDaemon(const HelperArgs &args,
                                             const std::string &cache_db) {
  // The backing tree is reached through `source_fd`, the clone, alone from
  // here on: never through a path again, which is what makes mounting dcfs
  // back over SOURCE itself (a supported configuration) safe.
  ASSIGN_OR_RETURN(
      FileDescriptor opened,
      BackingOpenat(DirFd::Cwd(), args.source, O_RDONLY | O_DIRECTORY),
      _ << "SOURCE " << args.source);
  ASSIGN_OR_RETURN(FileDescriptor source_fd, CloneSource(opened),
                   _ << "SOURCE " << args.source);
  HeldSourceMount held_source(std::move(opened));
  RETURN_IF_ERROR(RefuseIfForcedReadOnly(held_source, args.source));
  // What Init() declares to the kernel for passthrough (F169). Every backing
  // file is opened by handle on the clone, so on SOURCE's superblock: its
  // depth is every backing file's.
  ASSIGN_OR_RETURN(StackDepth backing_stack_depth,
                   BackingStackDepth(held_source));
  ASSIGN_OR_RETURN(struct stat backing_root, BackingFstat(source_fd));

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

  // One daemon per cache database: the instance lock (dcfs/instance_lock.h),
  // which the umount helper waits for.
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
                        .backing_stack_depth = backing_stack_depth,
                        .instance_lock = *std::move(instance_lock),
                        .sqlite_files = std::move(sqlite_files)};
}

// F1555: this run's mount, which may hold writable opens after it stops or
// crashes, recorded durably for the next start to look for
// (DirCacheFS::Adopt): its mount id, the first field of its line in
// `mountinfo` (TopmostMountEntry at `canonical`, the mount point as
// mountinfo names it), as fdinfo's mnt_id gives it, and its FUSE
// connection's number, the minor of its device ("0:N").
absl::Status RecordHeldMount(sqlite3::Connection &db,
                             std::string_view mountinfo,
                             std::string_view canonical) {
  std::optional<MountEntry> entry = TopmostMountEntry(mountinfo, canonical);
  uint64_t mount_id = 0;
  uint32_t connection = 0;
  std::pair<std::string_view, std::string_view> device =
      entry.has_value() ? absl::StrSplit(entry->device, ':')
                        : std::pair<std::string_view, std::string_view>();
  if (!entry.has_value() || entry->fstype != "fuse.dcfs" ||
      !absl::SimpleAtoi(entry->mount_id, &mount_id) ||
      !absl::SimpleAtoi(device.second, &connection)) {
    return FailedPreconditionErrorBuilder()
           << "no fuse.dcfs mount at " << canonical << " in mountinfo";
  }
  return db.Transaction(
      [&] {
        return AddHeldMount(
            db, HeldMount{.mount_id = mount_id, .connection = connection});
      },
      sqlite3::Durability::kSync);
}

// fusectl's f_type: fs/fuse/control.c:FUSE_CTL_SUPER_MAGIC (Linux v6.18),
// which no uapi header carries.
constexpr int64_t kFusectlSuperMagic = 0x65735543;
constexpr std::string_view kFuseConnections = "/sys/fs/fuse/connections";

// fusectl at /sys/fs/fuse/connections, where a start tells whether a dead
// mount of an earlier run still has open files (LiveHeldMounts), or nullopt
// when fusectl is not mounted there: then the start does not look for them
// (russ, 2026-12-16, row F1561: "If fusectl is not mounted, skip the scan
// and document the risk", "And log"). By path: at startup, before the
// mount.
std::optional<FileDescriptor> OpenFuseConnections() {
  absl::StatusOr<FileDescriptor> connections =
      BackingOpenat(DirFd::Cwd(), kFuseConnections, O_PATH | O_DIRECTORY);
  absl::StatusOr<struct statfs> fs =
      connections.ok() ? BackingFstatfs(*connections)
                       : absl::StatusOr<struct statfs>(connections.status());
  if (!fs.ok() || fs->f_type != kFusectlSuperMagic) return std::nullopt;
  return *std::move(connections);
}

// F1555: the held mounts whose FUSE connection still exists: its directory
// under `connections` (fusectl) lives as long as its superblock, which an
// open file pins (fuse_ctl_add_conn, fuse_conn_destroy, Linux v6.18;
// kernel_facts_dead_mount_test). One whose directory is gone holds nothing
// and goes without a scan; a reused number costs one scan, which the row's
// generation keeps from adopting (dcfs/dead_holders.h). Without fusectl
// none is looked for, with a WARNING (README, "Limitations").
absl::StatusOr<std::vector<HeldMount>> LiveHeldMounts(
    sqlite3::Connection &db, const std::optional<FileDescriptor> &connections) {
  if (!connections.has_value()) {
    LOG(WARNING) << "fusectl is not mounted at " << kFuseConnections
                 << ": the look for writers left open on a dead dcfs mount "
                    "of an earlier run is skipped, so such a writer's later "
                    "writes can leave the cache stale; mount fusectl (mount "
                    "-t fusectl fusectl "
                 << kFuseConnections << ") to close this";
    RETURN_IF_ERROR(ClearHeldMounts(db));
    return std::vector<HeldMount>();
  }
  ASSIGN_OR_RETURN(std::vector<HeldMount> held, ListHeldMounts(db));
  std::vector<HeldMount> live;
  for (const HeldMount &mount : held) {
    absl::StatusOr<struct stat> dir =
        BackingFstatat(*connections, absl::StrCat(mount.connection));
    if (dir.ok() || StatusToErrno(dir.status()) != ENOENT) {
      live.push_back(mount);
      continue;
    }
    RETURN_IF_ERROR(RemoveHeldMount(db, mount));
  }
  return live;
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

// What CheckMountpointsOnBacking found of a mountpoint on the backing: its
// identity as the cache records one (UpsertInode's), if it is on SOURCE's
// own device. A subvolume or a mount there is a stub or a covered
// directory, which has no inode row.
struct MountpointOnBacking {
  FileHandle handle;
  uint64_t backing_gen = 0;
  struct statx stx = {};
};

// dcfs.mountpoints' names (HelperOptions::mountpoints), before the cache is
// read: each must be a directory of SOURCE's root on the backing, which a
// mount can cover; a usage mistake otherwise.
absl::StatusOr<
    absl::flat_hash_map<std::string, std::optional<MountpointOnBacking>>>
CheckMountpointsOnBacking(const FileDescriptor &source_fd,
                          std::span<const std::string> names) {
  constexpr unsigned int kIdentityMask = STATX_BASIC_STATS | STATX_BTIME;
  ASSIGN_OR_RETURN(struct stat source, BackingFstat(source_fd));
  absl::flat_hash_map<std::string, std::optional<MountpointOnBacking>> found;
  for (const std::string &name : names) {
    absl::StatusOr<FileDescriptor> dir =
        BackingOpenat(source_fd, name, O_PATH | O_NOFOLLOW | O_DIRECTORY);
    if (!dir.ok()) {
      return MarkUsageError(InvalidArgumentErrorBuilder()
                            << "dcfs.mountpoints=" << name
                            << " must name a directory in SOURCE's root, for "
                               "a mount to cover: "
                            << dir.status());
    }
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(*dir, "", AT_EMPTY_PATH, kIdentityMask));
    if (stx.stx_dev_major != major(source.st_dev) ||
        stx.stx_dev_minor != minor(source.st_dev)) {
      found[name] = std::nullopt;
      continue;
    }
    ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(*dir));
    ASSIGN_OR_RETURN(uint64_t gen, ReadGeneration(*dir, stx.stx_mode));
    found[name] = MountpointOnBacking{
        .handle = std::move(handle), .backing_gen = gen, .stx = stx};
  }
  return found;
}

// After Startup, before serving: the rows the cache has for each of
// dcfs.mountpoints' names (NoteMountpoint, which forgets what is cached below
// each): the one its name leads to, and the row of the same backing
// directory if no name leads to it any more (a recovery that reset the
// root's names, a name made unknown), which an NFS handle could still reach.
// A name the cache knows is absent was made on the backing while dcfs served
// the root without it: CheckMountpointsOnBacking has just found the
// directory, so that is forgotten, and the name's first lookup finds it.
absl::Status NoteMountpointsInCache(
    Context &ctx,
    const absl::flat_hash_map<std::string, std::optional<MountpointOnBacking>>
        &found_on_backing) {
  for (const auto &[name, on_backing] : found_on_backing) {
    ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, kRootInode, name));
    if (found.kind == LookupResult::Kind::kNegative) {
      LOG(INFO) << "dcfs.mountpoints: " << EscapeBytes(name)
                << " is a directory of SOURCE's root, which the cache had as "
                   "absent (made there while dcfs served the root): "
                   "forgetting that";
      RETURN_IF_ERROR(ForgetName(ctx, kRootInode, name));
    }
    RETURN_IF_ERROR(NoteMountpoint(ctx, name, found.id));
    if (!on_backing.has_value()) continue;
    ASSIGN_OR_RETURN(
        std::optional<InodeId> row,
        RowOfBackingObject(ctx, on_backing->handle, on_backing->backing_gen,
                           on_backing->stx));
    if (row.has_value()) RETURN_IF_ERROR(NoteMountpoint(ctx, name, *row));
  }
  return absl::OkStatus();
}

// The daemon: everything after the wrapper has parsed and forked. Returns
// the exit status of a clean run, or why dcfs did not start or failed.
absl::StatusOr<int> RunDaemon(const MountRequest &request) {
  const HelperArgs &args = request.args;
  const HelperOptions &options = request.options;
  if (!options.cache_db.has_value()) {
    // Step 15.3 derives a default from the instance identity.
    return MarkUsageError(InvalidArgumentErrorBuilder()
                          << "dcfs.cache_db is required (the cache "
                             "database's path)");
  }
  // The cadence of the sync points (DirCacheFS::MaybeSyncNow): zero would
  // run one at every request, an infinite one none, and a negative one
  // means nothing. Checked as the duration the seconds become, since that
  // is what the cadence uses: absl::Seconds makes a value past its range
  // (1e300) infinite, rounds one below its resolution (1e-300) to zero, and
  // makes NaN negative infinity.
  const absl::Duration sync_interval =
      absl::Seconds(absl::GetFlag(FLAGS_sync_interval_sec));
  if (sync_interval <= absl::ZeroDuration() ||
      sync_interval == absl::InfiniteDuration()) {
    return MarkUsageError(InvalidArgumentErrorBuilder()
                          << "dcfs.sync_interval_sec must be positive and "
                             "finite as a duration, not "
                          << absl::GetFlag(FLAGS_sync_interval_sec) << " ("
                          << absl::FormatDuration(sync_interval) << ")");
  }
  const std::string cache_db = *options.cache_db;
  const char *mountpoint = args.mountpoint.c_str();
  absl::StatusOr<MountOptions> mount_opts =
      BuildMountOptions(options.fuse_options);
  if (!mount_opts.ok()) return MarkUsageError(mount_opts.status());
  LOG(INFO) << "dcfs " << kVersion << " starting: source=" << args.spec
            << " cache_db=" << cache_db << " mountpoint=" << mountpoint
            << " mount_options=" << absl::StrJoin(mount_opts->options, ",")
            << " attr_timeout_sec=" << absl::GetFlag(FLAGS_attr_timeout_sec)
            << " entry_timeout_sec=" << absl::GetFlag(FLAGS_entry_timeout_sec)
            << " sync_interval_sec=" << absl::GetFlag(FLAGS_sync_interval_sec)
            << " foreground=" << options.foreground;

  std::optional<FileDescriptor> fuse_connections = OpenFuseConnections();
  ASSIGN_OR_RETURN(PreparedDaemon prepared, PrepareDaemon(args, cache_db));
  // Held while the daemon runs: an umount of SOURCE's own mount then fails
  // with EBUSY, which the clone alone would not make it
  // (kernel_facts_clone_test.cc, C5).
  HeldSourceMount held_source = std::move(prepared.held_source);
  FileDescriptor source_fd = std::move(prepared.source_fd);
  StackDepth backing_stack_depth = prepared.backing_stack_depth;
  InstanceLock instance_lock = std::move(prepared.instance_lock);
  // Outlives `db`, declared after it.
  std::unique_ptr<SqliteFilesAt> sqlite_files =
      std::move(prepared.sqlite_files);

  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = cache_db}.Open());
  // On every return from here on, a failed fsync of the WAL
  // discards the cache, before `instance_lock` (declared before `db`) is
  // let go; the serving path's end invokes it at its place in the order.
  absl::Cleanup discard_if_poisoned = [&db, &cache_db] {
    DiscardIfPoisoned(db, cache_db);
  };
  RETURN_IF_ERROR(SqliteFilesAt::Reaches(db));
  MountFds mounts;
  absl::BitGen bitgen;
  Context ctx{.db = db, .mounts = mounts, .rng = bitgen};
  // Observes nothing, except in the testonly checking and recording builds
  // (see dcfs/protocol_events.h).
  Observe(ctx, &MainProtocolEvents());
  // How long the kernel lets a lazytime access time stay in memory (step
  // 23.8): atime-only dirty rows drive a sync point once that old.
  if (absl::StatusOr<std::string> value =
          ReadProcValue("/proc/sys/vm/dirtytime_expire_seconds");
      value.ok()) {
    int64_t seconds = 0;
    if (absl::SimpleAtoi(*value, &seconds) && seconds > 0) {
      ctx.writeback.atime_expiry = absl::Seconds(seconds);
    }
  } else {
    LOG(WARNING) << "vm.dirtytime_expire_seconds: " << value.status()
                 << "; atime-only dirty rows drive a sync point after "
                 << absl::FormatDuration(ctx.writeback.atime_expiry);
  }

  ASSIGN_OR_RETURN(auto mountpoints_on_backing,
                   CheckMountpointsOnBacking(source_fd, options.mountpoints));
  ctx.mountpoints.names.insert(options.mountpoints.begin(),
                               options.mountpoints.end());
  ASSIGN_OR_RETURN(RootIdentity root, ProbeRoot(ctx, source_fd));
  RETURN_IF_ERROR(Migrate(db, root));
  // InitRoot() also refuses a cache database built for a different
  // filesystem, but can't be given the cache database's path or an actionable
  // suggestion to put in its error (it only sees fds, not flags); do that
  // check here instead, before InitRoot, so the message names both.
  ASSIGN_OR_RETURN(DeviceId stored_device, GetSourceDeviceId(db));
  if (stored_device != root.device_id) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << cache_db << " was created for filesystem "
           << stored_device.ToString() << ", but SOURCE is on "
           << root.device_id.ToString()
           << "; delete the database to start a cold cache";
  }
  RETURN_IF_ERROR(CheckRootMatchesCache(ctx, source_fd, root, cache_db));
  // Before anything reads the cache: after an unclean shutdown, forget
  // whatever the dirty set says a power loss may have made wrong.
  ASSIGN_OR_RETURN(std::string boot_id, ReadBootId());
  RETURN_IF_ERROR(Startup(ctx, std::move(source_fd), boot_id));
  RETURN_IF_ERROR(NoteMountpointsInCache(ctx, mountpoints_on_backing));

  DirCacheFS::Options opts{
      .attr_timeout = absl::Seconds(absl::GetFlag(FLAGS_attr_timeout_sec)),
      .entry_timeout = absl::Seconds(absl::GetFlag(FLAGS_entry_timeout_sec)),
      .max_read = mount_opts->max_read,
      .sync_interval = sync_interval,
      // default_permissions and allow_other ahead of
      // --fuse_opt's; Init() checks the first is there.
      .mount_options = mount_opts->options,
      .backing_stack_depth = backing_stack_depth,
      // A copy: it shares the one descriptor.
      .proc_dir = request.dirs.proc,
  };

  DirCacheFS fs(ctx, opts);
  // F1555: the writable opens dead mounts of earlier runs still hold
  // become this run's, before it serves (DirCacheFS::Adopt).
  ASSIGN_OR_RETURN(std::vector<HeldMount> held_mounts,
                   LiveHeldMounts(db, fuse_connections));
  RETURN_IF_ERROR(fs.Adopt(held_mounts, request.dirs.proc));
  // What the kernel shows for the mount (mountinfo, df, findmnt): the spec
  // as written, with the type fuse.dcfs. libfuse's own escape for a comma.
  std::string fsname = absl::StrCat(
      "fsname=",
      absl::StrReplaceAll(args.spec, {{"\\", "\\\\"}, {",", "\\,"}}));
  std::vector<std::string> fuse_option_list = {
      "-o",          absl::StrJoin(opts.mount_options, ","), "-o", fsname, "-o",
      "subtype=dcfs"};
  if (options.read_only) {
    fuse_option_list.emplace_back("-o");
    fuse_option_list.emplace_back("ro");
  }
  std::vector<std::string> fuse_arg_strings = {std::string(kMountHelperName)};
  fuse_arg_strings.insert(fuse_arg_strings.end(), fuse_option_list.begin(),
                          fuse_option_list.end());
  std::vector<char *> fuse_arg_ptrs;
  fuse_arg_ptrs.reserve(fuse_arg_strings.size());
  for (std::string &arg : fuse_arg_strings) fuse_arg_ptrs.push_back(arg.data());

  struct fuse_args fuse_args = FUSE_ARGS_INIT(
      static_cast<int>(fuse_arg_ptrs.size()), fuse_arg_ptrs.data());
  absl::Cleanup cleanup_fuse_args = [&fuse_args]() {
    fuse_opt_free_args(&fuse_args);
  };

  struct fuse_lowlevel_ops ops = MakeFuseOps();
  struct fuse_session *session =
      fuse_session_new(&fuse_args, &ops, sizeof(ops), &fs);
  if (session == nullptr) {
    return InternalErrorBuilder() << "fuse_session_new failed";
  }
  fs.set_session(session);

  if (fuse_set_signal_handlers(session) != 0) {
    fuse_session_destroy(session);
    return InternalErrorBuilder() << "fuse_set_signal_handlers failed";
  }

  // Until the INIT is answered, the last ERROR is why a refused one failed.
  std::optional<LastErrorSink> last_error;
  last_error.emplace();
  // How mountinfo will name the mount point, taken now: once the mount is
  // there, resolving the path would ask this daemon, which is not serving yet.
  absl::StatusOr<std::string> canonical = CanonicalMountpoint(mountpoint);
  if (!canonical.ok()) {
    fuse_remove_signal_handlers(session);
    fuse_session_destroy(session);
    return canonical.status();
  }
  // Everything of the umount helper's lock file that can fail, before the
  // mount (russ, 2026-12-11, "Option 1": a failed start leaves nothing): the
  // lock file, locked, under a name of its own. After the mount it only gets
  // the device's name (PublishDaemonFiles). Removed on any return before
  // that.
  absl::StatusOr<PendingDaemonFiles> pending =
      PrepareDaemonFiles(std::move(request.dirs.lock_dir));
  if (!pending.ok()) {
    fuse_remove_signal_handlers(session);
    fuse_session_destroy(session);
    return pending.status();
  }
  if (fuse_session_mount(session, mountpoint) != 0) {
    fuse_remove_signal_handlers(session);
    fuse_session_destroy(session);
    return InternalErrorBuilder()
           << "fuse_session_mount(" << mountpoint << ") failed";
  }
  // dcfs never unmounts itself (russ, 2026-12-11: "Yes, on a signal just
  // leave a dead mount."): the administrator's umount ends a mount. Never
  // fuse_session_unmount, which unmounts the mount point by path (libfuse
  // 3.18.2, lib/mount.c:fuse_kern_unmount); the session's end is the
  // connection's (AbortConnection) and fuse_session_destroy. Only
  // fuse_session_unmount (or a FUSE_DESTROY, never sent to a plain fuse
  // mount) frees the mountpoint string fuse_session_mount strdup'd: it
  // stays until the daemon exits.
  auto end_session = [&] {
    AbortConnection(session, request.dirs.dev_null);
    fuse_remove_signal_handlers(session);
    fuse_session_destroy(session);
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

  absl::Status held = RecordHeldMount(db, *mountinfo, *canonical);
  if (!held.ok()) {
    end_session();
    LOG(ERROR) << "the mount at " << *canonical
               << " is left, dead, for umount: dcfs could not record it";
    return held;
  }

  // libfuse's loop, plus draining /dev/fuse at an interruption point so that a
  // request sees its own FUSE_INTERRUPT (dcfs/session_loop.h). The wrapper
  // waiting for this daemon is told when the kernel's FUSE_INIT has been
  // answered: from then on dcfs is serving.
  SessionLoop loop(session, ctx.request_unique);
  loop.SetOnInit([&request, &last_error] {
    last_error.reset();
    request.reporter.Ready();
  });
  // The start's last writes (the adoption, this run's held mount) come
  // after Startup's full check: the check again, on the state the
  // first request sees (the checking build's observers; the cost counter
  // publishes there, so no op's window counts them).
  ctx.events->CheckRunStarted(ctx);
  loop.AddOnReadable(fs.AdoptedCloses(), [&fs] { fs.OnAdoptedCloses(); });
  loop.AddOnReadable(fs.ScanDone(), [&fs] { fs.OnScanDone(); });
  // A failed fsync of the cache's WAL, in any request or
  // callback, ends the loop with that failure before it serves anything
  // else (formal/durability.tla's `poisoned`).
  loop.SetEndCheck([&fs] { return fs.CacheFailure(); });
  ctx.interrupts = &loop;
  ctx.kernel_cache = &loop;
  absl::Status served = loop.Run();
  ctx.interrupts = &NoInterrupts();
  ctx.kernel_cache = &NoKernelCache();

  // Shutdown order matters: the connection ends first, so that nothing can
  // send a request any more (a caller of the mount gets ENOTCONN), then the
  // session (DirCacheFS::Destroy, which joins the helper thread), and only
  // after that the backing filesystems are synced, the WAL checkpointed,
  // the shutdown marked clean and the cache database closed -- nothing
  // should still be able to write to it once we start closing it. The mount
  // stays, dead, until umount: said at INFO after a signal, and at ERROR if
  // dcfs never served it (its INIT unanswered). A poisoned cache gets no
  // clean shutdown (DiscardIfPoisoned).
  end_session();
  bool mount_gone = SayHowTheMountIsLeft(request.dirs.proc.fd(), *canonical,
                                         daemon_lock->device,
                                         /*served=*/!last_error.has_value());

  if (db.StorageFailure().ok()) {
    absl::Status finish_status = FinishRun(ctx);
    if (!finish_status.ok()) {
      LOG(WARNING) << "clean shutdown incomplete, the next start will "
                      "recover the dirty set: "
                   << finish_status;
    }
    // F1555: a clean stop with no writable open left leaves no dead mount
    // anyone writes through, so the next start looks for none.
    if (finish_status.ok() && !fs.WritersLeft()) {
      if (absl::Status cleared = db.Transaction(
              [&] { return ClearHeldMounts(db); }, sqlite3::Durability::kSync);
          !cleared.ok()) {
        LOG(WARNING) << "could not forget the held mounts (the next start "
                        "looks for their writable opens again): "
                     << cleared;
      }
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

// The wrapper: `mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] [-o OPTIONS]`.
// Returns its exit status.
int MountHelperMain(int argc, char *argv[]) {
  const std::vector<std::string> words(argv + 1, argv + argc);
  absl::StatusOr<HelperArgs> args = ParseHelperArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status() << "; usage: mount.dcfs SOURCE MOUNTPOINT "
               << "[-sfnv] [-N ns] [-o OPTIONS]";
    return 1;
  }
  if (args->version) {
    std::cout << "mount.dcfs (dcfs " << kVersion << ")" << '\n';
    return 0;
  }
  absl::StatusOr<HelperOptions> options = SplitHelperOptions(args->options);
  absl::Status checked = options.status();
  if (checked.ok()) checked = RequireRoot(kMountHelperName);
  if (checked.ok()) checked = RequireInitUserNamespace(kMountHelperName);
  if (checked.ok()) checked = RequireCapFsetid(kMountHelperName);
  if (checked.ok() && args->mount_namespace.has_value()) {
    checked = MarkUsageError(UnimplementedErrorBuilder()
                             << "Option -N is not supported");
  }
  if (checked.ok()) {
    for (const auto &[name, value] : options->flags) {
      checked = ApplyFlagOption(name, value);
      if (!checked.ok()) break;
    }
  }
  if (checked.ok() && !options->remount) {
    checked = MakePathsAbsolute(*args, *options);
  }
  if (checked.ok() && !options->remount) {
    // A mount point that is not a directory (a file mount point is refused,
    // decision 9).
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::Cwd(), args->mountpoint);
    if (!st.ok()) {
      checked = absl::StatusBuilder(st.status())
                << "MOUNTPOINT " << args->mountpoint;
    } else if (!S_ISDIR(st->st_mode)) {
      checked = MarkUsageError(
          InvalidArgumentErrorBuilder()
          << "MOUNTPOINT " << args->mountpoint
          << " is not a directory: a file cannot be a dcfs mount point");
    }
  }
  if (!checked.ok()) {
    LOG(ERROR) << checked;
    return ExitStatusFor(checked);
  }
  if (args->fake) return 0;
  if (options->remount) {
    // libmount merges fstab's options into a remount; the underlying mount
    // is not reachable from here, so those are what the line always said.
    if (std::vector<std::string> ignored = UnhonoredNativeOptions(*options);
        !ignored.empty()) {
      LOG(WARNING) << "a remount of dcfs changes only the dcfs mount "
                      "(dcfs.ro); ignoring the underlying mount's options "
                   << absl::StrJoin(ignored, ", ");
    }
    absl::Status remounted = RemountDcfs(args->mountpoint, options->read_only);
    if (!remounted.ok()) LOG(ERROR) << remounted;
    return remounted.ok() ? 0 : ExitStatusFor(remounted);
  }

  // Fork first, before the database, the mount or any thread: the daemon is
  // the child; this process waits for its report and exits with it.
  StartupReporter reporter;
  if (!options->foreground) {
    // Returns in the daemon (the child) only; the wrapper exits inside.
    absl::StatusOr<StartupReporter> forked = ForkDaemon();
    if (!forked.ok()) {
      LOG(ERROR) << forked.status();
      return ExitStatusFor(forked.status());
    }
    reporter = *std::move(forked);
  }
  // A daemon logs to syslog alone (its stderr is /dev/null), and the one
  // knob, the stderr threshold, governs it; a foreground dcfs logs to stderr.
  std::optional<SyslogSink> syslog_sink;
  if (!options->foreground) {
    syslog_sink.emplace(absl::StderrThreshold());
    if (!syslog_sink->unreachable().ok()) {
      // Through the waiting wrapper, on mount(8)'s stderr: the daemon's own
      // stderr is /dev/null (DetachDaemon), and its log is what is lost.
      reporter.Warn(absl::StrCat("the daemon's log is lost: ",
                                 syslog_sink->unreachable().ToString()));
    }
    absl::SetStderrThreshold(absl::LogSeverityAtLeast::kInfinity);
    absl::AddLogSink(&*syslog_sink);
  }
  absl::Cleanup remove_sink = [&syslog_sink] {
    if (syslog_sink.has_value()) absl::RemoveLogSink(&*syslog_sink);
  };

  absl::StatusOr<DaemonDirs> dirs = OpenDaemonDirs();
  absl::StatusOr<int> ran = dirs.ok() ? RunDaemon({.args = *args,
                                                   .options = *options,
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

// umount.fuse.dcfs and umount.fuse: `umount.fuse.dcfs TARGET [OPTIONS]`, as
// umount(8) runs it. Unmounts (umount -i, with the options) and waits for the
// daemon of a dcfs mount (dcfs/umount_helper.h). Returns umount(8)'s exit
// status, or 1 for a usage mistake.
int UmountHelperMain(int argc, char *argv[]) {
  const std::vector<std::string> words(argv + 1, argv + argc);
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
    std::cout << "umount.fuse.dcfs (dcfs " << kVersion << ")" << '\n';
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

int Main(int argc, char *argv[]) {
  // argv[0] dispatch (decision 5): mount(8) runs mount.dcfs, umount(8)
  // umount.fuse.dcfs (or umount.fuse, for every FUSE mount: dcfs/mount_dcfs.h).
  const std::string_view program = argc > 0 ? argv[0] : "";
  const size_t slash = program.rfind('/');
  const std::string_view name =
      slash == std::string_view::npos ? program : program.substr(slash + 1);
  // The umount helpers first, before any process setup: they run for other
  // users and other filesystems' unmounts (as umount.fuse), whose child
  // `umount -i` must see the umask it was run with, and a user who unmounts
  // their sshfs must not get a dcfs warning about a file limit.
  if (IsUmountHelperName(name)) {
    absl::InitializeLog();
    return UmountHelperMain(argc, argv);
  }
  // fsck.dcfs, run by fsck(8) and systemd-fsck before a mount (step 15.5):
  // the same, a helper that takes no part in the daemon's setup.
  if (IsFsckHelperName(name)) {
    absl::InitializeLog();
    return FsckMain(std::vector<std::string>(argv + 1, argv + argc));
  }
  // The backing create(2)-family syscalls (backing.h's MkdirAt/MknodAt/
  // CreateAt) run with the caller's umask, switched to around each one
  // (AsCaller; the kernel sends it with the request, see
  // FUSE_CAP_DONT_MASK in DirCacheFS::Init). The daemon's own umask is set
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
  if (IsMountHelperName(name)) return MountHelperMain(argc, argv);
  return PlainMain(argc, argv);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *argv[]) { return dcfs::Main(argc, argv); }
