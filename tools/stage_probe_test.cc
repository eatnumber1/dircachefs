// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test program for //tools:stage_test and //tools:stage_main_test: writes
// what the launcher gave it to the file in its first argument, and exits with
// the number in its second, or, if it is negative, dies of that signal.
//
// Lines: its own name (argv[0]), the working directory, the real and effective
// user numbers, the staged marker and the home directory.
#include <fcntl.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "tools/base/environment.h"
#include "tools/stage.h"

namespace dcfs {
namespace {

// The blocked signals, as /proc/self/status gives them: hexadecimal.
absl::StatusOr<std::string> BlockedSignals() {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open("/proc/self/status", O_RDONLY));
  ASSIGN_OR_RETURN(std::string status, ReadAll(fd));
  constexpr std::string_view kKey = "SigBlk:\t";
  size_t at = status.find(kKey);
  if (at == std::string::npos) return absl::NotFoundError("SigBlk");
  at += kKey.size();
  return status.substr(at, status.find('\n', at) - at);
}

absl::Status Write(std::string_view path, std::string_view argv0, int argc) {
  ASSIGN_OR_RETURN(std::string blocked, BlockedSignals());
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  ASSIGN_OR_RETURN(std::string directory, syscalls::getcwd());
  // chosen: rw-r--r--, a file for the test to read.
  constexpr mode_t kMode = 0644;
  ASSIGN_OR_RETURN(
      FileDescriptor out,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_TRUNC, kMode));
  std::string text =
      absl::StrCat("argv0=", argv0, "\nargc=", argc, "\ncwd=", directory,
                   "\nuid=", syscalls::getuid(), "\neuid=", syscalls::geteuid(),
                   "\nstaged=", environment[std::string(kStagedVariable)],
                   "\nsrcdir=", environment["TEST_SRCDIR"],
                   "\nhome=", environment["HOME"], "\nsigblk=", blocked, "\n");
  return BackingWrite(out, text.data(), text.size()).status();
}

// Tells the fifo `ready` that it runs, and waits on `hold`, which nobody
// opens for writing: it ends only by a signal.
absl::Status Wait(std::string_view ready, std::string_view hold) {
  ASSIGN_OR_RETURN(FileDescriptor told,
                   BackingOpenat(DirFd::kCwd, ready, O_WRONLY));
  constexpr std::string_view kText = "x";
  RETURN_IF_ERROR(BackingWrite(told, kText.data(), kText.size()).status());
  return BackingOpenat(DirFd::kCwd, hold, O_RDONLY).status();
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this program
// does not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  if (argc < 2) return 2;
  if (!dcfs::Write(args[1], args[0], argc).ok()) return 2;
  // At "wait" the arguments after it are the fifos: the program runs on only
  // by a signal's leave.
  constexpr int kWaiting = 5;  // the program, report, "wait", ready, hold
  constexpr int kMode = 2;
  constexpr int kReady = 3;
  constexpr int kHold = 4;
  if (argc == kWaiting && std::string_view(args[kMode]) == "wait") {
    return dcfs::Wait(args[kReady], args[kHold]).ok() ? 0 : 2;
  }
  int code = 0;
  if (argc > 2 && !absl::SimpleAtoi(args[2], &code)) return 2;
  if (code < 0) {
    dcfs::syscalls::kill(dcfs::syscalls::getpid(), -code).IgnoreError();
  }
  return code;
}
