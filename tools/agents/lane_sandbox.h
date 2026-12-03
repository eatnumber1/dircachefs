// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The one-lane sandbox: what bubblewrap (third_party/alpine: Alpine's
// bubblewrap-static, verified by bwrap_test) is given to run a command on the
// host's root filesystem, read-only, with the one lane's checkout and the
// shared Bazel caches and gate slots writable. Problem P2 is only that foremen
// do not step on each other
// (docs/plan/notes/lane-containment-model-2026-10-30.md): a lane writes only
// its own checkout, has a private /tmp and its own PID namespace, and shares
// the host's Bazel-gate slots. Not a security sandbox, not network containment
// and not a pinned image. Explicit ro_dirs can show a main checkout below HOME
// read-only, beneath the writable lane; rw_dirs expose output, CLI sessions and
// dashboard directories read-write. Neither list is inferred from the lane.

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

struct Config {
  // bubblewrap's program (execv does not search PATH). Only `Exec` reads it:
  // `BuildBwrapArgv` builds the argv alone, its element 0 the literal "bwrap".
  std::string bwrap;
  // The home directory to hide, as a clean absolute path.
  std::string home;
  // The lane's checkout, read-write, at the same path inside.
  std::string lane;
  // Directories bound read-only after HOME's tmpfs, before the lane and caches.
  std::vector<std::string> ro_dirs;
  // Directories bound read-write after the lane and credentials, before slots.
  // Both lists default empty; duplicate directories (also via links) are
  // refused.
  std::vector<std::string> rw_dirs;
  // The shared Bazel cache (~/.cache/bazel), read-write, at the same path.
  std::string bazel_cache;
  // The three directories below are bound at their own paths when named, and a
  // named one that does not exist is refused like the lane: the library binds
  // what it is given. The launcher program fills them in
  // (lane_sandbox_main.cc: the disk cache and the download when they exist, the
  // slots always, and it refuses to start a lane without the slots).
  //
  // Bazel's disk cache (`build --disk_cache` in .bazelrc,
  // ~/.cache/bazel-disk-cache), read-write: performance only, shared by every
  // lane.
  std::string disk_cache;
  // The bazelisk download (~/.cache/bazelisk), read-only: the lane uses what
  // the host fetched and never writes it.
  std::string bazelisk_cache;
  // The host's Bazel-gate slots (kHostGateSlots), read-write, bound AFTER the
  // private /tmp that would hide it: the lane's gate then counts its slots with
  // the host's, not apart from them (F309).
  std::string gate_slots;
  // Files below `home` that are bound read-only at their own paths. Empty
  // unless the caller deliberately lists some.
  std::vector<std::string> credential_files;
  // Character devices below /dev that are bound, read-write, at their own
  // paths on top of the minimal /dev bubblewrap's --dev makes. Empty
  // unless the caller lists some: no device is named by this library, so a
  // KVM guest's /dev/kvm is listed like any other.
  std::vector<std::string> devices;
  // An inherited descriptor (3 or more) that bubblewrap writes its JSON status
  // to (`--json-status-fd`, bwrap.xml of bubblewrap 0.12.0): a `child-pid`
  // object once it has forked the process that sets the sandbox up, and an
  // `exit-code` object when the command exits. A stream with no `exit-code`
  // is a bubblewrap that failed at setup (a `child-pid` may precede it) or was
  // killed (docs/plan/notes/lane-sandbox-2026-10-27.md, section 8). The
  // launcher keeps `execv`, so it cannot read the stream itself.
  std::optional<int> json_status_fd;
  // The names, of `host_environment`, the command is given besides HOME,
  // PATH and kInLaneSandbox; PATH among them replaces the default
  // /usr/bin:/bin. The values are NOT SECRET: each is an element of
  // bubblewrap's argv, which a local user reads from /proc/PID/cmdline unless
  // /proc is mounted with hidepid=1 or more (proc(5): hidepid=0 is the default
  // when the option is not given, and then everybody may see all /proc/PID
  // directories). A credential is a file in `credential_files`. A name that is
  // empty or has an '=' is refused.
  std::vector<std::string> pass_environment;
  // The caller's environment, to take those from.
  absl::flat_hash_map<std::string, std::string> host_environment;
  // The merge spool root; any rw_dir that equals, holds or lies in it is
  // refused. Default in launcher: HOME/.cache/dcfs/merge-spool.
  std::string spool_root;
};

// The variable, set to "1", that every command inside has: a foreman.py run
// inside a lane reads it and runs its CLIs in the sandbox it is in.
inline constexpr std::string_view kInLaneSandbox = "DCFS_IN_LANE_SANDBOX";

// Where the host's Bazel gates keep their slots (tools/agents/bazel_gate.py,
// LOCK_DIRECTORY): the launcher's default of Config::gate_slots.
inline constexpr std::string_view kHostGateSlots =
    "/tmp/opencode/dcfs-bazel-slots";

// `path` if it names a directory that exists (a link to one counts), else "":
// the launcher's check of what it binds when it was not told to, and of the
// gate slots, which it refuses a lane without (lane_sandbox_main.cc).
std::string DirectoryIfPresent(std::string_view path);

// bubblewrap's argv for `command`, its element 0 being "bwrap": the options
// of the sandbox, `--`, and the command. Fails, with the argv unbuilt, when a
// path is not a clean absolute one or does not exist, the lane, the cache or
// one of the other directories would show HOME, a credential file is not a
// regular file below HOME, a device is not a character device below /dev, a
// passed name is empty, has an '=' or is not in `host_environment`, `command`
// is empty, ro_dirs/rw_dirs repeat a directory, or a later writable bind would
// undo a read-only one (the lane is or holds an ro_dir; an rw_dir holds one or
// lies in one outside the lane). Checks follow realpath(3) for the source and
// the given path for the destination; the note's section 3 has the limit.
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
