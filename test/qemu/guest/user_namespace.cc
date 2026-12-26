// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/user_namespace.h"

#include <fcntl.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cstddef>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

// Writes `text` to the procfs file `path` in one write(2), as a user
// namespace's map must be written (user_namespaces(7)).
absl::Status WriteProc(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
  return BackingWrite(fd, text.data(), text.size()).status();
}

// Reads a pid from `socket`, maps that process's user namespace by `uid_map`
// and `gid_map`, runs `once_mapped`, and tells it so with one byte, whatever
// `once_mapped` returned (which this returns), so that the child never waits
// for it.
absl::Status MapUserNamespace(const FileDescriptor &socket,
                              std::string_view uid_map,
                              std::string_view gid_map,
                              absl::FunctionRef<absl::Status()> once_mapped) {
  pid_t pid = 0;
  ASSIGN_OR_RETURN(size_t n, BackingRead(socket, &pid, sizeof(pid)));
  if (n != sizeof(pid)) {
    return InternalErrorBuilder()
           << "The child sent no pid (" << n << " bytes)";
  }
  RETURN_IF_ERROR(WriteProc(absl::StrCat("/proc/", pid, "/uid_map"), uid_map));
  RETURN_IF_ERROR(WriteProc(absl::StrCat("/proc/", pid, "/gid_map"), gid_map));
  absl::Status done = once_mapped();
  absl::Status told = BackingWrite(socket, "m", 1).status();
  if (!told.ok()) done = std::move(told);
  return done;
}

}  // namespace

absl::StatusOr<std::string> InUserNamespace(
    std::string_view uid_map, std::string_view gid_map,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn,
    absl::FunctionRef<absl::Status()> once_mapped) {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[here, there] = ends;
  std::future<absl::Status> mapped =
      std::async(std::launch::async, MapUserNamespace, std::cref(here), uid_map,
                 gid_map, once_mapped);
  absl::StatusOr<std::string> result =
      InChild([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWUSER));
        pid_t pid = syscalls::getpid();
        RETURN_IF_ERROR(BackingWrite(there, &pid, sizeof(pid)).status());
        char ack = 0;
        ASSIGN_OR_RETURN(size_t n, BackingRead(there, &ack, 1));
        if (n != 1) {
          return InternalErrorBuilder() << "The user namespace was not mapped";
        }
        RETURN_IF_ERROR(syscalls::setgroups({}));
        return fn();
      });
  {
    // The mapper's read ends, if the child sent nothing, once no end of
    // `there` is left: the child's went with it.
    FileDescriptor closing = std::move(there);
  }
  absl::Status mapper = mapped.get();
  if (!mapper.ok()) result = std::move(mapper);
  return result;
}

absl::StatusOr<std::string> InUserNamespace(
    std::string_view gid_map,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  return InUserNamespace(kRootAlone, gid_map, fn,
                         [] { return absl::OkStatus(); });
}

}  // namespace dcfs
