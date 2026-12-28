// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/attached_strace.h"

// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::StatusOr<AttachedStrace> AttachedStrace::Start(
    pid_t pid, std::vector<std::string> options) {
  AttachedStrace attached;
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  attached.said_ = std::move(ends.first);
  std::vector<std::string> argv = std::move(options);
  argv.insert(argv.begin(), "/usr/bin/strace");
  argv.insert(argv.end(), {"-p", absl::StrCat(pid)});
  ASSIGN_OR_RETURN(attached.strace_,
                   Background::Fork(
                       [&] {
                         LogIfFailed(syscalls::dup2(ends.second, STDERR_FILENO),
                                     "what strace says");
                         LogIfFailed(syscalls::execv(argv[0], argv), "strace");
                         syscalls::_exit(kExitExecFailed);
                       },
                       "strace", SIGKILL));
  ends.second = FileDescriptor();
  // strace says that it is attached after it has stopped the process (strace
  // 6.1, src/strace.c:startup_attach), which runs on with its syscalls traced.
  std::string said;
  while (!absl::StrContains(said, "attached")) {
    constexpr size_t kALine = 256;
    std::array<char, kALine> part = {};
    ASSIGN_OR_RETURN(size_t size,
                     BackingRead(attached.said_, part.data(), part.size()));
    RET_CHECK_NE(size, 0u) << "strace ended: " << said;
    said.append(part.data(), size);
  }
  return attached;
}

}  // namespace dcfs
