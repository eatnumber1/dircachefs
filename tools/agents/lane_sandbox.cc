// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"

namespace dcfs::lane_sandbox {
namespace {

// What `PATH` is inside: the host's /usr/bin and /bin, which the bind of the
// host's root shows (on a merged-/usr host /bin is a link into /usr).
constexpr std::string_view kPath = "/usr/bin:/bin";

// Where the host's cgroup v2 hierarchy is mounted.
constexpr std::string_view kCgroupFiles = "/sys/fs/cgroup";
// The resolver's stub file: what /etc/resolv.conf links to on a host with
// systemd-resolved.
constexpr std::string_view kResolverStubFile =
    "/run/systemd/resolve/stub-resolv.conf";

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

// A bound directory: the one `path` leads to, which is neither HOME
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

// HOME, PATH (kPath unless the caller passes its own), the names of
// `host_environment` the caller passes, and the mark kInLaneSandbox last:
// bubblewrap sets its --setenv options in order, so a passed one cannot
// change it (lane_sandbox_guest_test, TheEnvironmentIsHomePathPwdAnd...).
absl::Status AppendEnvironment(std::vector<std::string> &argv,
                               const Config &config) {
  Append(argv, {"--setenv", "HOME", config.home});
  if (!absl::c_linear_search(config.pass_environment, "PATH")) {
    Append(argv, {"--setenv", "PATH", kPath});
  }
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
  Append(argv, {"--setenv", kInLaneSandbox, "1"});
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

// F663: /run holds the host's control sockets (Docker, the D-Bus buses,
// systemd, snapd, the screen session, gpg-agent). A socket file on a read-only
// bind still connects, so /run is an empty tmpfs (/var/run links to it) and
// only the resolver's stub file, which /etc/resolv.conf links to, is bound back
// read-only; `-try`: a host without systemd-resolved has none. bubblewrap
// creates the missing parent directories of a destination.
void AppendHostRun(std::vector<std::string> &argv) {
  Append(argv, {"--tmpfs", "/run"});
  Append(argv, {"--ro-bind-try", kResolverStubFile, kResolverStubFile});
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

// The resolved sources of `paths`, refusing one already in `seen`. One set is
// kept across both lists, so a directory (or a link to it) cannot be bound
// read-only and again read-write. Only equal directories are refused here;
// RefuseWritableOverReadOnly refuses the nested ones of the two lists.
absl::StatusOr<std::vector<std::string>> ResolveDirectoryList(
    std::string_view what, const std::vector<std::string> &paths,
    std::string_view home, absl::flat_hash_set<std::string> &seen) {
  std::vector<std::string> sources;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string resolved,
                     ResolveBoundDirectory(what, path, home));
    if (!seen.insert(resolved).second) {
      return InvalidArgumentErrorBuilder()
             << what << " '" << path << "' is a duplicate directory ('"
             << resolved << "') of an earlier entry of the two lists";
    }
    sources.push_back(std::move(resolved));
  }
  return sources;
}

// Whether a writable directory, bound after the ro_dirs and the lane, would
// undo a read-only bind (deploy note, item 8): one that lies in
// a read-only directory is writable over it, except in the lane, which is
// writable anyway, and one that holds a read-only directory covers it with a
// writable mount. Both the destination as named (`given`) and its resolved form
// (`resolved`) are checked against `ro`.
absl::Status RefuseWritableDirectoryOverReadOnly(
    std::string_view what, std::string_view given, std::string_view resolved,
    const std::vector<std::string> &ro, std::string_view lane,
    std::string_view config_lane) {
  for (const std::string &dir : ro) {
    for (std::string_view path : {resolved, given}) {
      if (IsOrContains(path, dir)) {
        return InvalidArgumentErrorBuilder()
               << what << " '" << given << "' (" << path
               << ") holds the read-only directory '" << dir
               << "': the writable bind comes after it and would cover it";
      }
      if (IsOrContains(dir, path) && !IsOrContains(lane, path) &&
          !IsOrContains(config_lane, path)) {
        return InvalidArgumentErrorBuilder()
               << what << " '" << given << "' (" << path
               << ") lies in the read-only directory '" << dir
               << "' and not in the lane '" << lane
               << "': the writable bind comes after it and would make it "
               << "writable";
      }
    }
  }
  return absl::OkStatus();
}

// Whether the lane, bound read-write after the ro_dirs, would undo a read-only
// bind (deploy note, item 14): a lane that is or holds a
// read-only directory makes it writable, a lane equal to the main checkout
// all of main. The destinations as named and the directories they lead to are
// both checked; a lane that lies in a read-only directory is the layout.
absl::Status RefuseLaneOverReadOnly(const Config &config, std::string_view lane,
                                    const std::vector<std::string> &ro) {
  for (size_t i = 0; i < ro.size(); ++i) {
    for (std::string_view lane_path : {std::string_view(config.lane), lane}) {
      for (std::string_view ro_path :
           {std::string_view(config.ro_dirs[i]), std::string_view(ro[i])}) {
        if (IsOrContains(lane_path, ro_path)) {
          return InvalidArgumentErrorBuilder()
                 << "lane '" << config.lane << "' (" << lane_path
                 << ") is or holds the read-only directory '"
                 << config.ro_dirs[i] << "' (" << ro_path
                 << "): the lane's writable bind comes after it and would "
                 << "make it writable";
        }
      }
    }
  }
  return absl::OkStatus();
}

// Whether the rw_dirs, bound after the ro_dirs and the lane, would undo a
// read-only bind: checks each directory's destination (as named and resolved).
absl::Status RefuseWritableOverReadOnly(const std::vector<std::string> &given,
                                        const std::vector<std::string> &rw,
                                        const std::vector<std::string> &ro,
                                        std::string_view lane,
                                        std::string_view config_lane) {
  for (size_t i = 0; i < rw.size(); ++i) {
    RETURN_IF_ERROR(RefuseWritableDirectoryOverReadOnly(
        "rw_dirs", given[i], rw[i], ro, lane, config_lane));
  }
  return absl::OkStatus();
}

// Whether a writable directory equals, holds or lies in the merge spool
// (deploy note, item 7): no worker inside the sandbox may write any
// part of the spool. `spool` (resolved, or as given when it does not exist) and
// `config_spool` are not empty.
absl::Status RefuseWritableOverSpool(std::string_view what,
                                     std::string_view given,
                                     std::string_view resolved,
                                     std::string_view spool,
                                     std::string_view config_spool) {
  for (std::string_view s : {spool, config_spool}) {
    if (IsOrContains(resolved, s) || IsOrContains(given, s)) {
      return InvalidArgumentErrorBuilder()
             << what << " '" << given << "' equals or holds the merge spool '"
             << s << "', which no worker may write";
    }
    if (IsOrContains(s, resolved) || IsOrContains(s, given)) {
      return InvalidArgumentErrorBuilder()
             << what << " '" << given << "' lies in the merge spool '" << s
             << "', which no worker may write";
    }
  }
  return absl::OkStatus();
}

void AppendDirectoryBinds(std::vector<std::string> &argv, std::string_view flag,
                          const std::vector<std::string> &sources,
                          const std::vector<std::string> &destinations) {
  for (size_t i = 0; i < sources.size(); ++i) {
    Append(argv, {flag, sources[i], destinations[i]});
  }
}

// Returns an error if any of the writable directories holds or lies in the
// spool root.
absl::Status RefuseAllWritableOverSpool(const Config &config,
                                        std::span<const std::string> rw_dirs,
                                        std::string_view cache,
                                        std::string_view disk_cache,
                                        std::string_view gate_slots) {
  if (config.spool_root.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(RequireCleanAbsolute("spool_root", config.spool_root));
  absl::StatusOr<std::string> resolved = syscalls::realpath(config.spool_root);
  std::string spool = resolved.ok() ? *std::move(resolved) : config.spool_root;
  for (size_t i = 0; i < rw_dirs.size(); ++i) {
    RETURN_IF_ERROR(RefuseWritableOverSpool(
        "rw_dirs", config.rw_dirs[i], rw_dirs[i], spool, config.spool_root));
  }
  RETURN_IF_ERROR(RefuseWritableOverSpool("bazel_cache", config.bazel_cache,
                                          cache, spool, config.spool_root));
  if (!disk_cache.empty()) {
    RETURN_IF_ERROR(RefuseWritableOverSpool(
        "disk_cache", config.disk_cache, disk_cache, spool, config.spool_root));
  }
  if (!gate_slots.empty()) {
    RETURN_IF_ERROR(RefuseWritableOverSpool(
        "gate_slots", config.gate_slots, gate_slots, spool, config.spool_root));
  }
  return absl::OkStatus();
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
  absl::flat_hash_set<std::string> directories;
  ASSIGN_OR_RETURN(
      std::vector<std::string> ro_dirs,
      ResolveDirectoryList("ro_dirs", config.ro_dirs, home, directories));
  ASSIGN_OR_RETURN(
      std::vector<std::string> rw_dirs,
      ResolveDirectoryList("rw_dirs", config.rw_dirs, home, directories));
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
  RETURN_IF_ERROR(RefuseLaneOverReadOnly(config, lane, ro_dirs));
  RETURN_IF_ERROR(RefuseWritableOverReadOnly(config.rw_dirs, rw_dirs, ro_dirs,
                                             lane, config.lane));
  RETURN_IF_ERROR(RefuseWritableDirectoryOverReadOnly(
      "bazel_cache", config.bazel_cache, cache, ro_dirs, lane, config.lane));
  if (!disk_cache.empty()) {
    RETURN_IF_ERROR(RefuseWritableDirectoryOverReadOnly(
        "disk_cache", config.disk_cache, disk_cache, ro_dirs, lane,
        config.lane));
  }
  if (!gate_slots.empty()) {
    RETURN_IF_ERROR(RefuseWritableDirectoryOverReadOnly(
        "gate_slots", config.gate_slots, gate_slots, ro_dirs, lane,
        config.lane));
  }
  RETURN_IF_ERROR(RefuseAllWritableOverSpool(config, rw_dirs, cache, disk_cache,
                                             gate_slots));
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

  AppendHostRoot(argv);
  // A new procfs of the PID namespace, a minimal /dev, and a /tmp of the
  // lane's own: an empty tmpfs, so nothing of the host's /tmp is seen and
  // nothing the lane makes there is the host's.
  Append(argv, {"--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp"});
  AppendHostRun(argv);
  // The strict `--dev-bind`: a listed device is one the caller asked for, so
  // its being missing is refused above rather than skipped (bwrap.xml of
  // bubblewrap 0.12.0: "--dev-bind-try ... ignores non-existent SRC").
  for (size_t i = 0; i < devices.size(); ++i) {
    Append(argv, {"--dev-bind", devices[i], config.devices[i]});
  }
  // The host's cgroup v2 files, read-only (a lane's tools read their own
  // cgroup's limits and controllers); `-try`: a host without them has none.
  Append(argv, {"--ro-bind-try", kCgroupFiles, kCgroupFiles});

  // HOME is an empty tmpfs that what follows is bound into; it hides anything
  // below HOME that the caller did not ask to expose. bubblewrap makes
  // the missing parent directories of a destination (bwrap.xml of bubblewrap
  // 0.12.0: "Any missing parent directories that are required to create a
  // specified destination are automatically created as needed").
  Append(argv, {"--tmpfs", config.home});
  AppendDirectoryBinds(argv, "--ro-bind", ro_dirs, config.ro_dirs);
  Append(argv, {"--bind", cache, config.bazel_cache});
  AppendOptionalBind(argv, "--bind", disk_cache, config.disk_cache);
  AppendOptionalBind(argv, "--ro-bind", bazelisk_cache, config.bazelisk_cache);
  Append(argv, {"--bind", lane, config.lane});
  for (size_t i = 0; i < credentials.size(); ++i) {
    Append(argv, {"--ro-bind", credentials[i], config.credential_files[i]});
  }
  AppendDirectoryBinds(argv, "--bind", rw_dirs, config.rw_dirs);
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
