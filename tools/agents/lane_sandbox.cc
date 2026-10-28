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

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"

namespace dcfs::lane_sandbox {
namespace {

// The files of /etc the sandbox shows, read-only, when the host has them:
// name resolution, user names, and the certificates TLS clients trust.
// `--ro-bind-try` skips a missing one (bwrap.xml of bubblewrap 0.12.0: "Equal
// to --ro-bind but ignores non-existent SRC").
constexpr std::string_view kEtcFiles[] = {
    "/etc/resolv.conf",     "/etc/hosts",     "/etc/nsswitch.conf",
    "/etc/passwd",          "/etc/group",     "/etc/ld.so.cache",
    "/etc/alternatives",    "/etc/localtime", "/etc/ssl",
    "/etc/ca-certificates",
};

// What `PATH` is inside: the host's /usr, through the links below.
constexpr std::string_view kPath = "/usr/bin:/bin";

// The root-level links of a merged-/usr host, to /usr.
constexpr std::pair<std::string_view, std::string_view> kUsrLinks[] = {
    {"usr/bin", "/bin"},
    {"usr/sbin", "/sbin"},
    {"usr/lib", "/lib"},
    {"usr/lib64", "/lib64"},
};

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

}  // namespace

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

  std::vector<std::string> argv = {"bwrap"};
  // One user, one PID and one mount namespace; no network namespace. The user
  // namespace is the strict option: `--unshare-user-try` would carry on
  // without one the kernel refused. --new-session is bubblewrap(1)'s answer to
  // TIOCSTI injection into the caller's terminal.
  Append(argv, {"--unshare-user", "--unshare-pid", "--die-with-parent",
                "--new-session", "--clearenv"});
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

  Append(argv, {"--ro-bind", "/usr", "/usr"});
  for (const auto &[target, link] : kUsrLinks) {
    Append(argv, {"--symlink", target, link});
  }
  for (std::string_view file : kEtcFiles) {
    Append(argv, {"--ro-bind-try", file, file});
  }
  Append(argv, {"--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp"});
  // The strict `--dev-bind`: a listed device is one the caller asked for, so
  // its being missing is refused above rather than skipped (bwrap.xml of
  // bubblewrap 0.12.0: "--dev-bind-try ... ignores non-existent SRC").
  for (size_t i = 0; i < devices.size(); ++i) {
    Append(argv, {"--dev-bind", devices[i], config.devices[i]});
  }

  // HOME is an empty tmpfs that what follows is bound into; bubblewrap makes
  // the missing parent directories of a destination (bwrap.xml of bubblewrap
  // 0.12.0: "Any missing parent directories that are required to create a
  // specified destination are automatically created as needed").
  Append(argv, {"--tmpfs", config.home});
  Append(argv, {"--bind", cache, config.bazel_cache});
  Append(argv, {"--bind", lane, config.lane});
  for (size_t i = 0; i < credentials.size(); ++i) {
    Append(argv, {"--ro-bind", credentials[i], config.credential_files[i]});
  }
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
