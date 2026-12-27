// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_SUBPROCESS_H_
#define BEDROCK_SUBPROCESS_H_

#include <sys/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock {

// Everything `fd` yields until its end; a failed read is an error, not the end.
absl::StatusOr<std::string> ReadAll(const FileDescriptor &fd);

// The environment this process was given or has made, each `NAME=value`: what
// execv(3) hands a program, for a caller that starts one with posix_spawn.
std::vector<std::string> CallersEnvironment();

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
  // Variables (name, value) laid over the caller's environment: a variable
  // the caller has is replaced, a repeated one is the last given (as setenv(3)
  // had it), a new one is added. RunProgram makes the child's whole
  // environment before it forks and the child hands it to execve(2), so any
  // number of threads may call RunProgram with an environment of its own: the
  // child sets nothing and takes no lock. A name that is empty or has '=' or a
  // NUL is an error of RunProgram, before anything is started.
  std::span<const std::pair<std::string, std::string>> environment = {};
  // Whether `environment` is the child's whole environment, with none of the
  // caller's own.
  bool replace_environment = false;
  // What the child reads on its standard input, then the end of it: none
  // (not absent, but empty) is zero bytes and the end. Absent, the child
  // has the caller's own. RunProgram sends it while it reads the output, so a
  // program that writes as it reads, as cat(1) does, never blocks both.
  std::optional<std::string_view> input = std::nullopt;
  // Called with each piece of the captured output as RunProgram reads it, while
  // the child runs on: for a caller that shows it before the child ends. The
  // pieces are the output in order, cut anywhere. Not called when nothing is
  // captured.
  std::optional<absl::FunctionRef<void(std::string_view)>> on_output =
      std::nullopt;
  // Whether the input and the captured output end when the child does, the
  // output with what is in it by then. Without this they end when every process
  // that has them has closed them: a daemon the child left running would keep
  // RunProgram from returning.
  bool output_ends_with_child = false;
  // A signalfd(2) of signals the caller has blocked: RunProgram sends the
  // child each one it reads, through a pidfd, so the caller ends as the child
  // does. A blocked signal stays pending for the next child; one that comes
  // as the child exits may reach it and go unheeded (exit_files runs before
  // exit_notify). The child starts with no signal blocked. Null: the signals
  // are the caller's own business. Why not a handler: row F1615.
  const FileDescriptor *forwarded_signals = nullptr;
  // The user the child becomes just before it executes the program, which the
  // caller must be privileged to allow: setgroups, setresgid and setresuid, in
  // that order, as the kernel's system calls on the child's one thread (not
  // glibc's, which take the lock of the thread list). If one fails the
  // program does not run (exit 127).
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
// be executed or whose directory cannot be entered exits 127 (126 when its
// output or input could not be redirected). The error is that of starting the
// child (a variable name that cannot be one, among others), reading its output
// or waiting for it; a child that was started is always waited for. The child
// allocates nothing and takes no lock before the program (syscalls::ExecPlan),
// so threads may call this at once; a failed call in it builds its status
// before it exits 127 or 126, and glibc's malloc is safe after a fork.
absl::StatusOr<ProgramRun> RunProgram(std::string_view path,
                                      std::span<const std::string> argv,
                                      Capture capture,
                                      const ProgramSetting &setting = {});

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_SUBPROCESS_H_
