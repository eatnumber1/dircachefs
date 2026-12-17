// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/syscalls_extra.h"

#include <asm-generic/socket.h>
#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/fd_raw.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace dcfs {

absl::Status Access(std::string_view path, int mode) {
  std::string path_str(path);
  if (::access(path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("access(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::Status Cachestat(const FileDescriptor &fd,
                       const struct cachestat_range &range,
                       struct cachestat &cstat, unsigned int flags) {
  if (::syscall(SYS_cachestat, DescriptorNumber(fd), &range, &cstat, flags) ==
      -1) {
    return ErrnoToStatus(errno, "cachestat");
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> IoSetup(unsigned events) {
  uint64_t context = 0;
  if (::syscall(SYS_io_setup, events, &context) == -1) {
    return ErrnoToStatus(errno, "io_setup");
  }
  return context;
}

absl::Status IoDestroy(uint64_t context) {
  if (::syscall(SYS_io_destroy, context) == -1) {
    return ErrnoToStatus(errno, "io_destroy");
  }
  return absl::OkStatus();
}

absl::Status Rseq(void *area, uint32_t length, int flags, uint32_t signature) {
  if (::syscall(SYS_rseq, area, length, flags, signature) == -1) {
    return ErrnoToStatus(errno, "rseq");
  }
  return absl::OkStatus();
}

absl::StatusOr<int> Bpf(int command, void *attr, unsigned size) {
  auto result = ::syscall(SYS_bpf, command, attr, size);
  if (result == -1) return ErrnoToStatus(errno, "bpf");
  return static_cast<int>(result);
}

absl::Status Reboot(int command) {
  if (::reboot(command) == -1) return ErrnoToStatus(errno, "reboot");
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> MemfdCreate(std::string_view name,
                                           unsigned int flags) {
  std::string name_str(name);
  int fd = ::memfd_create(name_str.c_str(), flags | MFD_CLOEXEC);
  if (fd == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("memfd_create(", EscapeBytes(name), ")"));
  }
  return FdAccess::Wrap(fd);
}

absl::StatusOr<ReceivedMessage> Recvmsg(const FileDescriptor &socket,
                                        std::span<std::byte> buffer,
                                        size_t max_fds) {
  // Aligned for struct cmsghdr.
  std::vector<uint64_t> control(
      (CMSG_SPACE(max_fds * sizeof(int)) + sizeof(uint64_t) - 1) /
      sizeof(uint64_t));
  struct iovec iov = {.iov_base = buffer.data(), .iov_len = buffer.size()};
  struct msghdr message = {};
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  message.msg_control = control.data();
  message.msg_controllen = control.size() * sizeof(uint64_t);
  ssize_t count = ::recvmsg(FdAccess::Get(socket), &message, MSG_CMSG_CLOEXEC);
  if (count == -1) return ErrnoToStatus(errno, "recvmsg");
  ReceivedMessage received;
  received.size = static_cast<size_t>(count);
  for (struct cmsghdr *header = CMSG_FIRSTHDR(&message); header != nullptr;
       header = CMSG_NXTHDR(&message, header)) {
    if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) {
      continue;
    }
    size_t count_fds = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    for (size_t i = 0; i < count_fds; ++i) {
      int fd = -1;
      std::memcpy(&fd, CMSG_DATA(header) + (i * sizeof(int)), sizeof fd);
      received.fds.push_back(FdAccess::Wrap(fd));
    }
  }
  // Owned already, so that a refusal closes them. The control buffer is
  // padded to alignment, so it can hold one more descriptor than asked for
  // (CMSG_SPACE(4) == CMSG_SPACE(8)).
  if ((message.msg_flags & MSG_CTRUNC) != 0 || received.fds.size() > max_fds) {
    return absl::DataLossError(
        absl::StrCat("more than ", max_fds, " descriptors were sent"));
  }
  return received;
}

absl::StatusOr<size_t> Sendmsg(const FileDescriptor &socket,
                               std::span<const std::byte> data,
                               std::span<const FileDescriptor *const> fds) {
  std::vector<uint64_t> control(
      (CMSG_SPACE(fds.size() * sizeof(int)) + sizeof(uint64_t) - 1) /
      sizeof(uint64_t));
  // sendmsg does not write through iov_base.
  struct iovec iov = {.iov_base = const_cast<std::byte *>(data.data()),
                      .iov_len = data.size()};
  struct msghdr message = {};
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  if (!fds.empty()) {
    message.msg_control = control.data();
    message.msg_controllen = CMSG_SPACE(fds.size() * sizeof(int));
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(fds.size() * sizeof(int));
    for (size_t i = 0; i < fds.size(); ++i) {
      int fd = FdAccess::Get(*fds[i]);
      std::memcpy(CMSG_DATA(header) + (i * sizeof(int)), &fd, sizeof fd);
    }
  }
  ssize_t count = ::sendmsg(FdAccess::Get(socket), &message, MSG_NOSIGNAL);
  if (count == -1) return ErrnoToStatus(errno, "sendmsg");
  return static_cast<size_t>(count);
}

absl::Status Shutdown(const FileDescriptor &socket, int how) {
  if (::shutdown(FdAccess::Get(socket), how) == -1) {
    return ErrnoToStatus(errno, "shutdown");
  }
  return absl::OkStatus();
}

namespace {

// The address of the Unix socket at `path`, or InvalidArgument for one that
// does not fit sun_path with its terminator (unix(7)).
absl::StatusOr<sockaddr_un> UnixAddress(std::string_view path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError(
        absl::StrCat("socket path too long: ", EscapeBytes(path)));
  }
  std::memcpy(address.sun_path, path.data(), path.size());
  return address;
}

absl::StatusOr<FileDescriptor> UnixStreamSocket() {
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd == -1) return ErrnoToStatus(errno, "socket");
  return FdAccess::Wrap(fd);
}

}  // namespace

absl::Status Listen(const FileDescriptor &socket, int backlog) {
  if (::listen(FdAccess::Get(socket), backlog) == -1) {
    return ErrnoToStatus(errno, "listen");
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> Accept4(const FileDescriptor &listener,
                                       int flags) {
  int fd = ::accept4(FdAccess::Get(listener), nullptr, nullptr,
                     flags | SOCK_CLOEXEC);
  if (fd == -1) return ErrnoToStatus(errno, "accept4");
  return FdAccess::Wrap(fd);
}

absl::StatusOr<FileDescriptor> ListenUnix(std::string_view path, int backlog) {
  ASSIGN_OR_RETURN(sockaddr_un address, UnixAddress(path));
  ASSIGN_OR_RETURN(FileDescriptor socket, UnixStreamSocket());
  if (::bind(FdAccess::Get(socket), reinterpret_cast<sockaddr *>(&address),
             sizeof address) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("bind(", EscapeBytes(path), ")"));
  }
  RETURN_IF_ERROR(Listen(socket, backlog));
  return socket;
}

absl::StatusOr<FileDescriptor> ConnectUnix(std::string_view path) {
  ASSIGN_OR_RETURN(sockaddr_un address, UnixAddress(path));
  ASSIGN_OR_RETURN(FileDescriptor socket, UnixStreamSocket());
  if (::connect(FdAccess::Get(socket), reinterpret_cast<sockaddr *>(&address),
                sizeof address) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("connect(", EscapeBytes(path), ")"));
  }
  return socket;
}

absl::StatusOr<FileDescriptor> AdoptInheritedDescriptor(int fd) {
  if (::fcntl(fd, F_GETFD) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("fcntl(", fd, ", F_GETFD)"));
  }
  return FdAccess::Wrap(fd);
}

std::vector<int> DescriptorNumbers(std::span<const FileDescriptor> fds) {
  std::vector<int> numbers;
  numbers.reserve(fds.size());
  for (const FileDescriptor &fd : fds) numbers.push_back(FdAccess::Get(fd));
  return numbers;
}

}  // namespace dcfs
