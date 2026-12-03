// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The launcher of a fake program written in Python (python_script.py). It is
// installed under the fake's name (a link to it, or a copy) and, run, starts
//   INTERPRETER NAME.py ARG...
// where NAME is the path it was started by, INTERPRETER the single line of
// NAME.interp (a path; a final newline is dropped) and ARG... its arguments.
// The environment is the one it got.
//
// Why not `#!INTERPRETER` in a script: a `#!` line holds at most
// BINPRM_BUF_SIZE = 256 bytes, the `#!` included (include/uapi/linux/binfmts.h
// of the pinned kernel), and the interpreter of a test run by Bazel on CI's
// runner is deeper than that. A binary has no such line. Why not a `#!/bin/sh`
// script that execs the interpreter: no new shell (russ, 2026-10-31: "no new
// shell. Only C++.").
//
// NAME is what the kernel was given to execute (getauxval(3), AT_EXECFN), not
// argv[0]: execvp(3) leaves argv[0] as its caller wrote it, `bazel`, when it
// finds the program on PATH, and only the path it execs is complete. For a
// link that is the link's path, so the files sit beside the link.
//
// It refuses with a message on standard error and the status 127 (sh(1): not
// found) when a file is missing or the interpreter cannot be executed.

#include <elf.h>
#include <sys/auxv.h>

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"

namespace {

namespace syscalls = dcfs::syscalls;

// The status of a launcher that starts nothing: sh(1)'s "command not found".
constexpr int kRefused = 127;

// Starts the interpreter on the script beside `invoked`, with the arguments
// `args` (the launcher's own name first); returns only when it cannot. The
// statuses of the calls name the file they are about.
absl::Status Launch(std::string_view invoked,
                    const std::vector<std::string_view> &args) {
  std::string script = absl::StrCat(invoked, ".py");
  ASSIGN_OR_RETURN(std::string line, dcfs::testonly::ReadFileToString(
                                         absl::StrCat(invoked, ".interp")));
  std::string interpreter(absl::StripSuffix(line, "\n"));
  // The interpreter would say it cannot open the script and end with 2; the
  // fake says which file is missing.
  RETURN_IF_ERROR(syscalls::stat(script).status());
  std::vector<std::string> argv = {interpreter, script};
  // The first of `args` is the launcher's own name, if there is one: execve(2)
  // takes an empty argv, which Linux before 5.18 passes on as argc 0 (since
  // 5.18 it makes it {""}), and begin() + 1 would pass end().
  argv.insert(argv.end(), std::next(args.begin(), args.empty() ? 0 : 1),
              args.end());
  return syscalls::execv(interpreter, argv);
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The kernel gives every program the path it executed: the auxiliary vector
  // always has AT_EXECFN (getauxval(3), Linux 2.6.26 on).
  std::string_view invoked(
      // NOLINTNEXTLINE(performance-no-int-to-ptr): the value is a pointer.
      reinterpret_cast<const char *>(getauxval(AT_EXECFN)));
  absl::Status failed =
      Launch(invoked, std::vector<std::string_view>(argv, argv + argc));
  absl::FPrintF(stderr, "py_fake: %s\n", failed.ToString());
  return kRefused;
}
