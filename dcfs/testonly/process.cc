// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/process.h"

#include <stdlib.h>  // NOLINT(modernize-deprecated-headers): include-cleaner finds WIFEXITED here
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/fd.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"

namespace dcfs::testonly {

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
  std::memcpy(address.sun_path, path.data(), path.size());
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  RETURN_IF_ERROR(syscalls::bind(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return fd;
}

}  // namespace dcfs::testonly
