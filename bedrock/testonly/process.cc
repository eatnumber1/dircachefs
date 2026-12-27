// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/process.h"

#include <fcntl.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers): include-cleaner finds WIFEXITED here
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>

#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"

namespace bedrock {

std::string DescribeWaitStatus(int wait_status) {
  if (WIFEXITED(wait_status)) {
    return absl::StrCat("exited with status ", WEXITSTATUS(wait_status));
  }
  return absl::StrCat("was killed by signal ", WTERMSIG(wait_status));
}

absl::Status RunCommand(const std::vector<std::string> &argv) {
  RET_CHECK(!argv.empty()) << "RunCommand of no command";
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    // Only returns on failure. 127 is the status a shell gives a command it
    // cannot find (bash(1), EXIT STATUS: "returns a status of 127"; a command
    // found but not executable gets 126).
    constexpr int kExecFailedStatus = 127;
    syscalls::execv(argv[0], argv).IgnoreError();
    syscalls::_exit(kExecFailedStatus);
  }
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, 0).status());
  if (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0) {
    return absl::OkStatus();
  }
  return InternalErrorBuilder() << "`" << absl::StrJoin(argv, " ") << "` "
                                << DescribeWaitStatus(wait_status);
}

absl::StatusOr<pid_t> RunCopiedProgram(const std::string &path) {
  ASSIGN_OR_RETURN(std::string program, ReadFileToString("/bin/busybox"));
  RETURN_IF_ERROR(WriteStringToFile(path, program));
  constexpr mode_t kExecutable = 0755;
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, kExecutable, 0));
  // It runs once posix_spawn returns (posix_spawn(3): an error of the exec is
  // the call's).
  std::vector<std::string> argv = {"sleep", "infinity"};
  return syscalls::posix_spawn(path, {}, argv, {});
}

absl::Status EndProgram(pid_t pid) {
  RETURN_IF_ERROR(syscalls::kill(pid, SIGKILL));
  return syscalls::waitpid(pid, nullptr, 0).status();
}

void JoinUntilGone(std::thread &thread, pid_t tid) {
  thread.join();
  std::string entry = absl::StrCat("/proc/self/task/", tid);
  while (syscalls::stat(entry).ok()) std::this_thread::yield();
}

absl::StatusOr<std::vector<int>> DescriptorsOn(pid_t pid,
                                               std::string_view path) {
  ASSIGN_OR_RETURN(struct stat file, syscalls::stat(path));
  std::string fds = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(fds));
  std::vector<int> found;
  for (const std::string &name : names) {
    int fd = -1;
    RET_CHECK(absl::SimpleAtoi(name, &fd)) << fds << " has the entry " << name;
    ASSIGN_OR_RETURN(struct stat st,
                     syscalls::stat(absl::StrCat(fds, "/", name)));
    if (st.st_dev == file.st_dev && st.st_ino == file.st_ino) {
      found.push_back(fd);
    }
  }
  absl::c_sort(found);
  return found;
}

absl::StatusOr<FileDescriptor> BoundUnixDatagramSocket(std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError(
        absl::StrCat("socket path too long: ", path));
  }
  path.copy(address.sun_path, path.size());
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  RETURN_IF_ERROR(syscalls::bind(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return fd;
}

absl::StatusOr<FileDescriptor> UserNamespaceMappingRootTo(uid_t outside) {
  return UserNamespaceWithMap(absl::StrCat("0 ", outside, " 1\n"));
}

absl::StatusOr<FileDescriptor> UserNamespaceWithMap(std::string_view map) {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    // One byte says the namespace is unshared; the read then waits for the
    // parent's end to close (EOF), so that /proc/<pid> stays for its maps.
    char byte = 0;
    if (ends.first.Close().ok() && syscalls::unshare(CLONE_NEWUSER).ok() &&
        syscalls::send(ends.second, &byte, 1, MSG_NOSIGNAL).ok()) {
      BackingRead(ends.second, &byte, 1).status().IgnoreError();
    }
    syscalls::_exit(0);
  }
  // On every return the child's read ends and it is reaped. Neither can fail
  // here (an open descriptor, a child of this process), so neither is kept.
  absl::Cleanup reap = [&ends, pid] {
    ends.first.Close().IgnoreError();
    int wait_status = 0;
    syscalls::waitpid(pid, &wait_status, 0).status().IgnoreError();
  };
  // The child holds the only other copy of its end: its exit is our EOF.
  RETURN_IF_ERROR(ends.second.Close());
  char byte = 0;
  ASSIGN_OR_RETURN(size_t got, BackingRead(ends.first, &byte, 1));
  if (got == 0) {
    return InternalErrorBuilder()
           << "the child exited before it unshared a user namespace";
  }
  // Each map is set by one write, which is whole or an error
  // (kernel/user_namespace.c:map_write, Linux v6.18).
  for (std::string_view name : {"uid_map", "gid_map"}) {
    ASSIGN_OR_RETURN(
        FileDescriptor file,
        syscalls::open(absl::StrCat("/proc/", pid, "/", name), O_WRONLY));
    RETURN_IF_ERROR(BackingWrite(file, map.data(), map.size()).status());
  }
  return syscalls::open(absl::StrCat("/proc/", pid, "/ns/user"), O_RDONLY);
}

}  // namespace bedrock
