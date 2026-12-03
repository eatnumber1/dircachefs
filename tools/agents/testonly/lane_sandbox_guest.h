// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests that run lane_sandbox_launcher in a QEMU guest share: a
// host root made of a directory, entered like switch_root does, the launcher
// run in it (as root) with its output and its bubblewrap status stream read
// back, and the check that killing the launcher ends every process inside.
//
// The guest's / is the initramfs, which bubblewrap cannot pivot_root away
// from (pivot_root(2): EINVAL when the old root is the rootfs), so each run
// starts like switch_root: a new mount namespace, the host directory of the
// test moved onto /, and busybox's chroot into it (EnterHostRoot).

#ifndef TOOLS_AGENTS_TESTONLY_LANE_SANDBOX_GUEST_H_
#define TOOLS_AGENTS_TESTONLY_LANE_SANDBOX_GUEST_H_

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::testonly {

// The guest's busybox, which `chroot` is run from.
inline constexpr std::string_view kGuestBusybox = "/bin/busybox";

// Creates or truncates `path` with `mode`, which it also sets (umask aside).
absl::Status WriteFile(std::string_view path, std::string_view contents,
                       mode_t mode);

// `path` is copied to `to`, which is made executable.
absl::Status CopyExecutable(std::string_view path, std::string_view to);

// Makes `path` and every directory above it that is missing.
absl::Status MakeDirectories(std::string_view path);

// Runs in the new mount namespace of EnterHostRoot, after `host` has its
// /proc and /dev and before it is moved onto /: where a test mounts what the
// host root is to hold below `host`.
using Setup = absl::AnyInvocable<absl::Status() const>;

// The state of the process that will become the launcher, in its own mount
// namespace: `host` is moved onto /, and busybox's chroot enters it. The
// process stays what it was, a child of the test, so its pid is the
// launcher's.
absl::Status EnterHostRoot(const std::string &host, const Setup &setup = {});

// An ordinary user to run the launcher as. Root enters the host root (that
// needs the mount namespace and chroot), then `program` of the host root,
// run as `program runas UID GID COMMAND...` (lane_sandbox_probe's `runas`),
// drops to the ids and executes the launcher. bubblewrap then needs the user
// namespace an ordinary user may make.
struct RunAs {
  uid_t uid;
  gid_t gid;
  // The path, in the host root, of the program that drops privileges.
  std::string program;
};

struct StartOptions {
  Setup setup;
  std::optional<RunAs> run_as;
  // The descriptor number the launcher inherits as the write end of a pipe
  // whose read end is `Started::status`.
  std::optional<int> status_fd;
};

// What a launcher run did.
struct Outcome {
  int exit_status = -1;  // WEXITSTATUS, or -signal
  std::string output;    // standard output and standard error, interleaved
  std::string status;    // what was written to the status descriptor
};

// A started launcher: the child's pid, and the read ends of its output and of
// its status stream (invalid without `status_fd`).
struct Started {
  pid_t pid;
  FileDescriptor output;
  FileDescriptor status;
};

// Forks a child that enters `host` and executes `launcher_argv` there.
absl::StatusOr<Started> Start(const std::string &host,
                              const std::vector<std::string> &launcher_argv,
                              const StartOptions &options = {});

// Reads the output and the status to their ends and waits for the child.
absl::StatusOr<Outcome> Finish(Started started);

// The launcher `started` runs the probe's `daemon` subcommand: waits until
// the daemon is up and returns its pid as the guest sees it (the host pid
// namespace of the test), found among the processes below the launcher by the
// pid the daemon calls itself.
absl::StatusOr<pid_t> WaitForDaemon(const Started &started);

// The launcher `started` runs the probe's `daemon` subcommand: kills it with
// SIGKILL and expects every process below it, the daemon the probe left
// behind in its own session included, to be dead. Fatal failures of gtest.
void ExpectSigkillOfTheLauncherEndsEveryProcessInside(Started started);

// The launcher `started` runs the probe's `catch-term MARKER`, whose SIGTERM
// handler creates the file `marker` (a path the test sees). Sends SIGTERM to
// the LAUNCHER, as foreman's stop does (stop_running_children): the launcher
// dies of it, the payload is killed without its handler having run (no
// `marker`), and every process below it is dead. A wrapped stop is a hard
// kill: the payload never sees SIGTERM. Fatal failures of gtest.
void ExpectSigtermOfTheLauncherIsAHardKillOfThePayload(
    Started started, const std::string &ran_marker,
    const std::string &term_marker);

// The control of the above: the same payload given SIGTERM itself, from
// outside, runs its handler (creates `marker`) and exits 0, the launcher
// after it, so a missing `marker` above is the payload not having been told.
void ExpectSigtermOfThePayloadRunsItsHandler(Started started,
                                             const std::string &ran_marker,
                                             const std::string &term_marker);

}  // namespace dcfs::testonly

#endif  // TOOLS_AGENTS_TESTONLY_LANE_SANDBOX_GUEST_H_
