// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SUBPROCESS_H_
#define DCFS_SUBPROCESS_H_

#include <sys/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs {

// Everything `fd` yields until its end; a failed read is an error, not the end.
absl::StatusOr<std::string> ReadAll(const FileDescriptor &fd);

// What of a child's output RunProgram collects; whatever it does not is the
// caller's own descriptor.
enum class Capture {
  kNothing,
  kStdout,  // the child's standard output
  kOutput,  // its standard output and error, interleaved
};

struct ProgramRun {
  int wait_status = 0;  // as wait(2) gives it; decode with WIF* and W*
  std::string output;   // what `capture` asked for
};

// The user a child becomes: its real, effective and saved user and group, and
// no supplementary group.
struct ChildCredentials {
  uid_t uid;
  gid_t gid;
};

// Where the child starts, beyond the caller's own state.
struct ProgramSetting {
  // The directory it starts in; empty for the caller's.
  std::string_view directory = {};
  // Variables (name, value) added to, or replacing in, the caller's
  // environment. The child sets them with setenv(3), which is not
  // async-signal-safe: "After a fork() in a multithreaded program, the child
  // can safely call only async-signal-safe functions" (fork(2)). A caller
  // that passes any, or replace_environment, has one thread when it calls
  // RunProgram.
  std::span<const std::pair<std::string, std::string>> environment = {};
  // Whether `environment` is the child's whole environment: the child clears
  // the one it inherited (clearenv(3)) before it sets them.
  bool replace_environment = false;
  // What the child reads on its standard input, then the end of it: none
  // (not absent, but empty) is zero bytes and the end. Absent, the child
  // has the caller's own. RunProgram sends it while it reads the output, so a
  // program that writes as it reads, as cat(1) does, never blocks both.
  std::optional<std::string_view> input = std::nullopt;
  // A signalfd(2) of signals the caller has blocked: RunProgram sends the
  // child each one it reads, through a pidfd, so the caller ends as the child
  // does. A blocked signal stays pending for the next child; one that comes
  // as the child exits may reach it and go unheeded (exit_files runs before
  // exit_notify). The child starts with no signal blocked. Null: the signals
  // are the caller's own business. Why not a handler: row F1615.
  const FileDescriptor *forwarded_signals = nullptr;
  // The user the child becomes just before it executes the program, which the
  // caller must be privileged to allow: setgroups, setresgid and setresuid, in
  // that order. If one fails the program does not run (exit 127).
  std::optional<ChildCredentials> credentials = std::nullopt;
  // Whether the child is killed (SIGKILL) when the caller ends, however it
  // ends, so that a caller that cannot clean up after itself leaves no
  // program running. Set after `credentials` and, as to the process that
  // called RunProgram, as its only thread: a change of credentials clears the
  // setting (prctl(2), PR_SET_PDEATHSIG), and it is tied to the thread that
  // forked. A caller that has gone before the child sets it is noticed
  // (the parent is no longer the caller that called RunProgram): the program
  // does not run (exit 127).
  bool die_with_caller = false;
};

// Runs the program at `path` with `argv` (argv[0] is the name it sees for
// itself; `path` is not searched for) and waits for it. A program that cannot
// be executed, whose directory cannot be entered or whose environment cannot
// be set (a name that setenv(3) refuses) exits 127 (126 when its output or
// input could not be redirected). The error is that of starting the child,
// reading its output or waiting for it; a child that was started is always
// waited for.
absl::StatusOr<ProgramRun> RunProgram(std::string_view path,
                                      std::span<const std::string> argv,
                                      Capture capture,
                                      const ProgramSetting &setting = {});

}  // namespace dcfs

#endif  // DCFS_SUBPROCESS_H_
