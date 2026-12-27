// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/process_in_call.h"

// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers): include-cleaner finds WIFSTOPPED here
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/syscalls_extra.h"

namespace bedrock {
namespace {

// Waits until the child `pid` is stopped by `signal`.
absl::Status AwaitStop(pid_t pid, int signal) {
  int status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &status, 0).status());
  if (WIFSTOPPED(status) && WSTOPSIG(status) == signal) {
    return absl::OkStatus();
  }
  return InternalErrorBuilder() << "not a stop by " << signal << ": " << status;
}

}  // namespace

absl::StatusOr<ProcessInCall> ProcessInCall::Start(const ProcSyscall &call) {
  std::array<SyscallArgument, kSyscallArguments> args;
  std::ranges::copy(call.args, args.begin());
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    // Made as `call` is, so that `call` is the next one: ThreadSanitizer's
    // kill(2) makes another after the signal.
    std::array<SyscallArgument, kSyscallArguments> stop = {
        static_cast<uint64_t>(syscalls::getpid()), uint64_t{SIGSTOP}};
    bool ok = Ptrace(PTRACE_TRACEME, 0).ok() &&
              MakeSyscall(SYS_kill, stop).ok() &&
              MakeSyscall(call.number, args).ok();
    syscalls::_exit(ok ? 0 : 1);
  }
  ProcessInCall child(pid);
  RETURN_IF_ERROR(AwaitStop(pid, SIGSTOP));
  // The next system call is `call`, and stops the child before it is made.
  RETURN_IF_ERROR(Ptrace(PTRACE_SYSCALL, pid));
  RETURN_IF_ERROR(AwaitStop(pid, SIGTRAP));
  return child;
}

ProcessInCall::~ProcessInCall() {
  if (pid_ == 0) return;
  LogIfFailed(syscalls::kill(pid_, SIGKILL), "a child held in a system call");
  LogIfFailed(syscalls::waitpid(pid_, nullptr, 0), "the end of that child");
}

}  // namespace bedrock
