// SPDX-License-Identifier: MIT
#include "tools/agents/lane_sandbox.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "third_party/debian/lane_rootfs_extract.h"

namespace dcfs::lane_sandbox {
namespace {

// What `PATH` is inside: the host's /usr/bin and /bin, which the bind of the
// host's root shows (on a merged-/usr host /bin is a link into /usr).
constexpr std::string_view kPath = "/usr/bin:/bin";

// Where the host's cgroup v2 hierarchy is mounted.
constexpr std::string_view kCgroupFiles = "/sys/fs/cgroup";

// The root-level names of a rootfs that are not bound from it: the launcher
// mounts onto /proc, /dev, /tmp, the HOME tmpfs (/home is where HOME usually
// is), the cgroup files (/sys) and /run's users, and a destination the image
// lacks cannot be made under a read-only bind; /etc is a tmpfs of its own
// (docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, section 3).
constexpr std::string_view kLauncherOwnedNames[] = {
    "proc", "sys", "dev", "tmp", "home", "run", "etc",
};

// The first descriptor number an inherited one can have: 0, 1 and 2 are the
// command's own standard input, output and error (stdin(3)).
constexpr int kFirstInheritedFd = 3;

// A clean absolute path: leading '/', no '//', no trailing '/', no '.' or
// '..' component, and not the root. `what` names it in the refusal.
absl::Status RequireCleanAbsolute(std::string_view what,
                                  std::string_view path) {
  bool clean = path.size() > 1 && path.front() == '/' && path.back() != '/';
  if (clean) {
    for (std::string_view part : absl::StrSplit(path.substr(1), '/')) {
      if (part.empty() || part == "." || part == "..") clean = false;
    }
  }
  if (!clean) {
    return InvalidArgumentErrorBuilder()
           << what << " must be a clean absolute path (not the root, no "
           << "'//', '.' or '..'), not '" << path << "'";
  }
  return absl::OkStatus();
}

// Whether `dir` is `path` or a directory above it.
bool IsOrContains(std::string_view dir, std::string_view path) {
  return path == dir ||
         (path.size() > dir.size() && absl::StartsWith(path, dir) &&
          path[dir.size()] == '/');
}

// Where a clean absolute path leads, and what is there.
struct Resolved {
  std::string path;
  struct stat st;
};

// Where the clean absolute `path` leads (realpath(3)), which must exist; the
// same call bubblewrap makes of a bind's source. A stat(2) of that answer
// failing is the same refusal as the path not existing: it is only the path
// going away between the two calls.
absl::StatusOr<Resolved> Resolve(std::string_view what, std::string_view path) {
  RETURN_IF_ERROR(RequireCleanAbsolute(what, path));
  absl::StatusOr<std::string> resolved = syscalls::realpath(path);
  absl::StatusOr<struct stat> st =
      resolved.ok() ? syscalls::stat(*resolved) : resolved.status();
  if (!st.ok()) {
    return NotFoundErrorBuilder()
           << what << " '" << path << "' does not exist: " << st.status();
  }
  return Resolved{.path = *std::move(resolved), .st = *st};
}

// The directory `path` leads to.
absl::StatusOr<std::string> ResolveDirectory(std::string_view what,
                                             std::string_view path) {
  ASSIGN_OR_RETURN(Resolved resolved, Resolve(what, path));
  if (!S_ISDIR(resolved.st.st_mode)) {
    return InvalidArgumentErrorBuilder()
           << what << " '" << path << "' is not a directory";
  }
  return resolved.path;
}

// A directory bound read-write: the one `path` leads to, which is neither HOME
// nor above it, since binding that would show HOME, whose being hidden is the
// point. `home` is already resolved.
absl::StatusOr<std::string> ResolveBoundDirectory(std::string_view what,
                                                  std::string_view path,
                                                  std::string_view home) {
  ASSIGN_OR_RETURN(std::string resolved, ResolveDirectory(what, path));
  if (IsOrContains(resolved, home)) {
    return InvalidArgumentErrorBuilder()
           << what << " '" << path << "' leads to '" << resolved
           << "', the home directory '" << home
           << "' or a directory above it, so binding it would show home";
  }
  return resolved;
}

// The regular file below `home` (resolved) that `path` leads to.
absl::StatusOr<std::string> ResolveCredentialFile(std::string_view path,
                                                  std::string_view home) {
  ASSIGN_OR_RETURN(Resolved resolved, Resolve("credential file", path));
  if (!IsOrContains(home, resolved.path) || resolved.path == home) {
    return InvalidArgumentErrorBuilder()
           << "credential file '" << path << "' leads to '" << resolved.path
           << "', which is not below the home '" << home << "'";
  }
  if (!S_ISREG(resolved.st.st_mode)) {
    return InvalidArgumentErrorBuilder()
           << "credential file '" << path << "' is not a regular file";
  }
  return resolved.path;
}

// The character device below /dev that `path` leads to. The destination is the
// given path, which has to be below /dev: the sandbox's /dev is where a device
// is, and a listed one is not bound anywhere else.
absl::StatusOr<std::string> ResolveDevice(std::string_view path) {
  ASSIGN_OR_RETURN(Resolved resolved, Resolve("device", path));
  if (!absl::StartsWith(path, "/dev/")) {
    return InvalidArgumentErrorBuilder()
           << "device '" << path << "' is not below /dev/";
  }
  if (!S_ISCHR(resolved.st.st_mode)) {
    return InvalidArgumentErrorBuilder()
           << "device '" << path << "' is not a character device";
  }
  return resolved.path;
}

void Append(std::vector<std::string> &argv,
            std::initializer_list<std::string_view> words) {
  for (std::string_view word : words) argv.emplace_back(word);
}

// Whether `path` is a directory itself, not a link to one.
bool IsHostDirectory(std::string_view path) {
  absl::StatusOr<struct stat> st =
      backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  return st.ok() && S_ISDIR(st->st_mode);
}

// The names in the directory `path`, sorted.
absl::StatusOr<std::vector<std::string>> ListNames(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   syscalls::open(path, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(std::vector<lane_rootfs::DirectoryEntry> entries,
                   lane_rootfs::ListDirectory(dir));
  std::vector<std::string> names;
  names.reserve(entries.size());
  for (lane_rootfs::DirectoryEntry &entry : entries) {
    names.push_back(std::move(entry.name));
  }
  return names;
}

// What the rootfs entry at `source` becomes at `dest`: a directory is bound
// read-only, a link recreated with its target as the image has it, and a
// regular file bound too if `files`. Anything else (a root-level file, a
// socket) is not shown.
absl::Status AppendRootfsEntry(std::vector<std::string> &argv,
                               const std::string &source,
                               const std::string &dest, bool files) {
  ASSIGN_OR_RETURN(struct stat st,
                   backing::Fstatat(DirFd::Cwd(), source, AT_SYMLINK_NOFOLLOW));
  if (S_ISDIR(st.st_mode) || (files && S_ISREG(st.st_mode))) {
    Append(argv, {"--ro-bind", source, dest});
  } else if (S_ISLNK(st.st_mode)) {
    // The lstat above found a link, in a tree nothing writes while the
    // launcher runs (the extractor renames a finished tree into place), so
    // readlink(2) has no failure a test can reach (its ERRORS): EACCES,
    // ELOOP, ENAMETOOLONG and ENOTDIR for the path prefix lstat just walked;
    // EFAULT and EINVAL for a zero-size buffer are ours; EIO and ENOMEM are
    // not caused by a test. What is left needs the entry changed between the
    // two calls: ENOENT if it vanishes, EINVAL if it is replaced by a file
    // that is no link, ENOTDIR if a prefix component becomes a non-directory.
    // That race has no test; the error is returned, not ignored.
    ASSIGN_OR_RETURN(std::string target, syscalls::readlink(source));
    Append(argv, {"--symlink", target, dest});
  }
  return absl::OkStatus();
}

bool IsHostEtcFile(std::string_view path) {
  return absl::c_linear_search(kEtcHostFiles, path);
}

// The mounts of /usr, the root-level directories and /etc for a rootfs
// (resolved), as docs/plan/notes/lane-rootfs-wiring-2026-10-28.md section 3
// has them. /etc is a tmpfs before anything is bound into it, or the binds
// would be hidden, and so that a file the image lacks can be added: a bind
// onto a read-only /etc could not make its mount point.
absl::Status AppendRootfs(std::vector<std::string> &argv,
                          const std::string &rootfs) {
  ASSIGN_OR_RETURN(
      std::string usr,
      ResolveDirectory("rootfs usr", absl::StrCat(rootfs, "/usr")));
  // The rootfs is the only source of /usr: a link out of it would show a host
  // directory there (`rootfs` is resolved already; IsOrContains compares
  // whole path components).
  if (!IsOrContains(rootfs, usr)) {
    return InvalidArgumentErrorBuilder()
           << "rootfs usr '" << rootfs << "/usr' leads to '" << usr
           << "', outside the rootfs";
  }
  Append(argv, {"--ro-bind", usr, "/usr"});
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(rootfs));
  for (const std::string &name : names) {
    if (name == "usr" || absl::c_linear_search(kLauncherOwnedNames, name)) {
      continue;
    }
    RETURN_IF_ERROR(AppendRootfsEntry(argv, absl::StrCat(rootfs, "/", name),
                                      absl::StrCat("/", name), false));
  }
  Append(argv, {"--tmpfs", "/etc"});
  std::string etc = absl::StrCat(rootfs, "/etc");
  if (IsHostDirectory(etc)) {
    ASSIGN_OR_RETURN(std::vector<std::string> entries, ListNames(etc));
    for (const std::string &name : entries) {
      std::string dest = absl::StrCat("/etc/", name);
      // The host's file is bound over the image's regular file; over the link
      // bubblewrap would make there it cannot be. So for a name the host
      // supplies the host's file wins and the image's link is not made: the
      // image's own target (its /etc/localtime, say) is never shown, and where
      // the host lacks the file, --ro-bind-try binds nothing and the name is
      // absent from /etc although the image has a link for it
      // (docs/plan/notes/lane-sandbox-2026-10-27.md, section 8).
      absl::StatusOr<struct stat> st = backing::Fstatat(
          DirFd::Cwd(), absl::StrCat(etc, "/", name), AT_SYMLINK_NOFOLLOW);
      if (IsHostEtcFile(dest) && st.ok() && S_ISLNK(st->st_mode)) continue;
      RETURN_IF_ERROR(
          AppendRootfsEntry(argv, absl::StrCat(etc, "/", name), dest, true));
    }
  }
  for (std::string_view file : kEtcHostFiles) {
    Append(argv, {"--ro-bind-try", file, file});
  }
  return absl::OkStatus();
}

absl::Status ValidateJsonStatusFd(const Config &config) {
  if (config.json_status_fd.has_value() &&
      *config.json_status_fd < kFirstInheritedFd) {
    return InvalidArgumentErrorBuilder()
           << "json_status_fd " << *config.json_status_fd
           << " is not an inherited descriptor (" << kFirstInheritedFd
           << " or more; 0, 1 and 2 are the command's own input and output)";
  }
  return absl::OkStatus();
}

// HOME and PATH, and the names of `host_environment` the caller passes.
absl::Status AppendEnvironment(std::vector<std::string> &argv,
                               const Config &config) {
  Append(argv, {"--setenv", "HOME", config.home, "--setenv", "PATH", kPath});
  for (const std::string &name : config.pass_environment) {
    // environ(7): an entry is NAME=VALUE, so a name with an '=' or without
    // characters is not one `--setenv` could set.
    if (name.empty() || absl::StrContains(name, '=')) {
      return InvalidArgumentErrorBuilder()
             << "'" << name << "' is not a valid environment variable name";
    }
    auto value = config.host_environment.find(name);
    if (value == config.host_environment.end()) {
      return InvalidArgumentErrorBuilder()
             << "environment variable '" << name << "' to pass is not set";
    }
    Append(argv, {"--setenv", name, value->second});
  }
  return absl::OkStatus();
}

// The host's root filesystem, read-only: /usr, /bin, /etc and the rest are the
// host's own. Everything the lane may write is bound over it afterwards, and
// /tmp and HOME are hidden by a tmpfs mounted over them. bubblewrap 0.12.0:
// `--help` says "--ro-bind SRC DEST  Bind mount the host path SRC readonly on
// DEST"; bubblewrap.c says "We always bind directories recursively, otherwise
// this would let us access files that are otherwise covered on the host", and
// bind-mount.c remounts each submount read-only, so the host's other
// filesystems come along (docs/plan/notes/lane-sandbox-2026-10-27.md, §10).
void AppendHostRoot(std::vector<std::string> &argv) {
  Append(argv, {"--ro-bind", "/", "/"});
}

// A directory that is bound at its own path when named: the one `path` leads
// to, or "" when `path` is empty. `what` names it in a refusal.
absl::StatusOr<std::string> ResolveOptionalBoundDirectory(
    std::string_view what, std::string_view path, std::string_view home) {
  if (path.empty()) return std::string();
  return ResolveBoundDirectory(what, path, home);
}

// `flag` binds `source` (resolved) at `dest` (as given), if there is one.
void AppendOptionalBind(std::vector<std::string> &argv, std::string_view flag,
                        const std::string &source, const std::string &dest) {
  if (!source.empty()) Append(argv, {flag, source, dest});
}

}  // namespace

std::string DirectoryIfPresent(std::string_view path) {
  return ResolveDirectory("default", path).ok() ? std::string(path)
                                                : std::string();
}

absl::StatusOr<std::vector<std::string>> BuildBwrapArgv(
    const Config &config, std::span<const std::string> command) {
  if (command.empty()) {
    return InvalidArgumentErrorBuilder() << "no command to run";
  }
  ASSIGN_OR_RETURN(std::string home, ResolveDirectory("home", config.home));
  ASSIGN_OR_RETURN(std::string lane,
                   ResolveBoundDirectory("lane", config.lane, home));
  ASSIGN_OR_RETURN(
      std::string cache,
      ResolveBoundDirectory("bazel_cache", config.bazel_cache, home));
  ASSIGN_OR_RETURN(
      std::string disk_cache,
      ResolveOptionalBoundDirectory("disk_cache", config.disk_cache, home));
  ASSIGN_OR_RETURN(std::string bazelisk_cache,
                   ResolveOptionalBoundDirectory("bazelisk_cache",
                                                 config.bazelisk_cache, home));
  ASSIGN_OR_RETURN(
      std::string gate_slots,
      ResolveOptionalBoundDirectory("gate_slots", config.gate_slots, home));
  std::vector<std::string> credentials;
  for (const std::string &file : config.credential_files) {
    ASSIGN_OR_RETURN(std::string resolved, ResolveCredentialFile(file, home));
    credentials.push_back(std::move(resolved));
  }

  std::vector<std::string> devices;
  for (const std::string &device : config.devices) {
    ASSIGN_OR_RETURN(std::string resolved, ResolveDevice(device));
    devices.push_back(std::move(resolved));
  }

  std::string rootfs;
  if (!config.rootfs.empty()) {
    ASSIGN_OR_RETURN(rootfs,
                     ResolveBoundDirectory("rootfs", config.rootfs, home));
  }
  RETURN_IF_ERROR(ValidateJsonStatusFd(config));

  std::vector<std::string> argv = {"bwrap"};
  // One user, one PID and one mount namespace; no network namespace, so the
  // lane shares the host's network: P2 is not network containment, and a
  // namespace for the network is made by an option (`--unshare-net`,
  // `--unshare-all`) that nothing here passes. The user namespace is the
  // strict option: `--unshare-user-try` would carry on without one the kernel
  // refused. --new-session is bubblewrap(1)'s answer to TIOCSTI injection into
  // the caller's terminal.
  Append(argv, {"--unshare-user", "--unshare-pid", "--die-with-parent",
                "--new-session", "--clearenv"});
  if (config.json_status_fd.has_value()) {
    Append(argv, {"--json-status-fd", absl::StrCat(*config.json_status_fd)});
  }
  RETURN_IF_ERROR(AppendEnvironment(argv, config));

  if (rootfs.empty()) {
    AppendHostRoot(argv);
  } else {
    RETURN_IF_ERROR(AppendRootfs(argv, rootfs));
  }
  // A new procfs of the PID namespace, a minimal /dev, and a /tmp of the
  // lane's own: an empty tmpfs, so nothing of the host's /tmp is seen and
  // nothing the lane makes there is the host's.
  Append(argv, {"--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp"});
  // The strict `--dev-bind`: a listed device is one the caller asked for, so
  // its being missing is refused above rather than skipped (bwrap.xml of
  // bubblewrap 0.12.0: "--dev-bind-try ... ignores non-existent SRC").
  for (size_t i = 0; i < devices.size(); ++i) {
    Append(argv, {"--dev-bind", devices[i], config.devices[i]});
  }
  // The host's cgroup v2 files, read-only (a lane's tools read their own
  // cgroup's limits and controllers); `-try`: a host without them has none.
  Append(argv, {"--ro-bind-try", kCgroupFiles, kCgroupFiles});

  // HOME is an empty tmpfs that what follows is bound into; it hides the main
  // checkout, the other lanes and the user's files below HOME. bubblewrap makes
  // the missing parent directories of a destination (bwrap.xml of bubblewrap
  // 0.12.0: "Any missing parent directories that are required to create a
  // specified destination are automatically created as needed").
  Append(argv, {"--tmpfs", config.home});
  Append(argv, {"--bind", cache, config.bazel_cache});
  AppendOptionalBind(argv, "--bind", disk_cache, config.disk_cache);
  AppendOptionalBind(argv, "--ro-bind", bazelisk_cache, config.bazelisk_cache);
  Append(argv, {"--bind", lane, config.lane});
  for (size_t i = 0; i < credentials.size(); ++i) {
    Append(argv, {"--ro-bind", credentials[i], config.credential_files[i]});
  }
  // The host's gate slots, after the tmpfs of /tmp that would hide them (and
  // of HOME, for a directory below it): a lane whose slots are hidden counts
  // its Bazel gate's slots apart from the host's (F309).
  AppendOptionalBind(argv, "--bind", gate_slots, config.gate_slots);
  Append(argv, {"--chdir", config.lane, "--"});
  argv.insert(argv.end(), command.begin(), command.end());
  return argv;
}

absl::Status Exec(const Config &config, std::span<const std::string> command) {
  ASSIGN_OR_RETURN(std::vector<std::string> argv,
                   BuildBwrapArgv(config, command));
  RETURN_IF_ERROR(RequireCleanAbsolute("bwrap", config.bwrap));
  absl::StatusOr<struct stat> st = syscalls::stat(config.bwrap);
  if (!st.ok()) {
    return absl::StatusBuilder(st.status()) << " (the bwrap to run)";
  }
  if (!S_ISREG(st->st_mode) || (st->st_mode & S_IXUSR) == 0) {
    return NotFoundErrorBuilder()
           << "bwrap '" << config.bwrap << "' is not an executable file";
  }
  // execv(2) returns only on failure (dcfs/syscalls_process.h).
  return syscalls::execv(config.bwrap, argv);
}

}  // namespace dcfs::lane_sandbox
