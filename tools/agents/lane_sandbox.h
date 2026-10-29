// SPDX-License-Identifier: MIT
// The one-lane sandbox: what bubblewrap (third_party/alpine: Alpine's
// bubblewrap-static, verified by bwrap_test) is given to run a command with
// what one agent lane needs and nothing else of the host's. Not a security
// sandbox: it keeps one lane from seeing the main checkout and the other
// lanes, and the shared Bazel cache is writable by every lane on purpose.

#ifndef TOOLS_AGENTS_LANE_SANDBOX_H_
#define TOOLS_AGENTS_LANE_SANDBOX_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::lane_sandbox {

// The files of /etc that name the host's network and users, not software: name
// resolution, user names and the time zone. The sandbox shows them, read-only,
// when the host has them, also over a lane rootfs's own /etc
// (docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, section 6, item 1).
// `--ro-bind-try` skips a missing one (bwrap.xml of bubblewrap 0.12.0: "Equal
// to --ro-bind but ignores non-existent SRC").
inline constexpr std::string_view kEtcHostFiles[] = {
    "/etc/resolv.conf", "/etc/hosts",  "/etc/nsswitch.conf",
    "/etc/localtime",   "/etc/passwd", "/etc/group",
};

struct Config {
  // bubblewrap's program (execv does not search PATH). Only `Exec` reads it:
  // `BuildBwrapArgv` builds the argv alone, its element 0 the literal "bwrap".
  std::string bwrap;
  // The home directory to hide, as a clean absolute path.
  std::string home;
  // The lane's checkout, read-write, at the same path inside.
  std::string lane;
  // The shared Bazel cache (~/.cache/bazel), read-write, at the same path.
  std::string bazel_cache;
  // Files below `home` that are bound read-only at their own paths. Empty
  // unless the caller deliberately lists some.
  std::vector<std::string> credential_files;
  // Character devices below /dev that are bound, read-write, at their own
  // paths on top of the minimal /dev bubblewrap's --dev makes. Empty
  // unless the caller lists some: no device is named by this library, so a
  // KVM guest's /dev/kvm is listed like any other.
  std::vector<std::string> devices;
  // The lane root filesystem, an extracted directory (third_party/debian:
  // lane_rootfs_extract; docs/plan/notes/lane-rootfs-wiring-2026-10-28.md,
  // sections 3 and 6): its /usr, its other root-level directories and its
  // /etc are what the sandbox shows, and the host's /usr is not. Empty: the
  // host's /usr and root-level links, as before. A directory that is HOME or
  // above it is refused like the lane and the cache.
  std::string rootfs;
  // An inherited descriptor (3 or more) that bubblewrap writes its JSON status
  // to (`--json-status-fd`, bwrap.xml of bubblewrap 0.12.0): a `child-pid`
  // object once it has forked the process that sets the sandbox up, and an
  // `exit-code` object when the command exits. A stream with no `exit-code`
  // is a bubblewrap that failed at setup (a `child-pid` may precede it) or was
  // killed (lane_sandbox_rootfs_guest_test). The launcher keeps `execv`, so
  // it cannot read the stream itself.
  std::optional<int> json_status_fd;
  // The names, of `host_environment`, the command is given besides HOME and
  // PATH. The values are NOT SECRET: each is an element of bubblewrap's argv,
  // which a local user reads from /proc/PID/cmdline unless /proc is mounted
  // with hidepid=1 or more (proc(5): hidepid=0 is the default when the option
  // is not given, and then everybody may see all /proc/PID directories). A
  // credential is a file in
  // `credential_files`. A name that is empty or has an '=' is refused.
  std::vector<std::string> pass_environment;
  // The caller's environment, to take those from.
  absl::flat_hash_map<std::string, std::string> host_environment;
};

// bubblewrap's argv for `command`, its element 0 being "bwrap": the options
// of the sandbox, `--`, and the command. Fails, with the argv unbuilt, when a
// path is not a clean absolute one or does not exist, the lane or the cache
// would show HOME, a credential file is not a regular file below HOME, a
// device is not a character device below /dev, a passed name is empty, has an
// '=' or is not in `host_environment`, or `command` is empty. The checks are
// on where a path leads (realpath(3)): the resolved path is the bind source,
// the given one the destination. The note's section 3 has the limit: the
// checks and the mounts are not one atomic step.
absl::StatusOr<std::vector<std::string>> BuildBwrapArgv(
    const Config &config, std::span<const std::string> command);

// Replaces this process by bubblewrap running `command` in the sandbox of
// `config`, so the process's PID is bubblewrap's monitor and killing it ends
// every process inside (the payload's daemonized children too:
// `--die-with-parent`, and the PID namespace's init). Returns only on
// failure, the command not run and never run another way: no setup failure
// falls back to running it outside the sandbox. docs/plan/notes/
// lane-sandbox-2026-10-27.md has what the command sees, the lifecycle, PID
// ownership, exit and signal semantics, and the limits.
absl::Status Exec(const Config &config, std::span<const std::string> command);

}  // namespace dcfs::lane_sandbox

#endif  // TOOLS_AGENTS_LANE_SANDBOX_H_
