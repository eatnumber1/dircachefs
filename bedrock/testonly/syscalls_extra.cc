// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/syscalls_extra.h"

#include <asm-generic/socket.h>
#include <fcntl.h>
#include <linux/aio_abi.h>
#include <linux/bpf_common.h>
#include <linux/filter.h>
#include <linux/io_uring.h>
#include <linux/mman.h>
#include <linux/perf_event.h>
#include <linux/seccomp.h>
#include <sys/epoll.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/reboot.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {

absl::Status Access(std::string_view path, int mode) {
  std::string path_str(path);
  if (::access(path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("access(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> Personality(uint64_t persona) {
  int previous = ::personality(persona);
  if (previous == -1) return ErrnoToStatus(errno, "personality");
  return static_cast<uint64_t>(previous);
}

absl::StatusOr<size_t> Sendfile(const FileDescriptor &out,
                                const FileDescriptor &in, off_t offset,
                                size_t count) {
  ssize_t sent =
      ::sendfile(FdAccess::Get(out), FdAccess::Get(in), &offset, count);
  if (sent == -1) return ErrnoToStatus(errno, "sendfile");
  return static_cast<size_t>(sent);
}

absl::Status Madvise(void *addr, size_t length, int advice) {
  if (::madvise(addr, length, advice) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("madvise(", advice, ")"));
  }
  return absl::OkStatus();
}

absl::Status Mprotect(void *addr, size_t length, int prot) {
  if (::mprotect(addr, length, prot) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("mprotect(", prot, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<void *> Mremap(void *addr, size_t length, size_t new_length) {
  void *moved = ::mremap(addr, length, new_length, MREMAP_MAYMOVE);
  if (moved == MAP_FAILED) return ErrnoToStatus(errno, "mremap");
  return moved;
}

absl::Status RemapFilePages(void *addr, size_t length, size_t pgoff) {
  if (::remap_file_pages(addr, length, 0, pgoff, 0) == -1) {
    return ErrnoToStatus(errno, "remap_file_pages");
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

absl::Status MadviseDontFork(void *address, size_t length) {
  if (::madvise(address, length, MADV_DONTFORK) == -1) {
    return ErrnoToStatus(errno, "madvise(MADV_DONTFORK)");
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

namespace {

absl::Status IoSubmitOne(uint64_t context, uint16_t opcode,
                         const FileDescriptor &fd, void *buffer, size_t bytes,
                         uint64_t offset, uint64_t tag) {
  struct iocb request = {};
  request.aio_data = tag;
  request.aio_lio_opcode = opcode;
  request.aio_fildes = static_cast<uint32_t>(DescriptorNumber(fd));
  request.aio_buf = reinterpret_cast<uint64_t>(buffer);
  request.aio_nbytes = bytes;
  request.aio_offset = static_cast<int64_t>(offset);
  struct iocb *requests[] = {&request};
  if (::syscall(SYS_io_submit, context, 1L, requests) != 1) {
    return ErrnoToStatus(errno, "io_submit");
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status IoSubmitRead(uint64_t context, const FileDescriptor &fd,
                          std::span<std::byte> buffer, uint64_t offset,
                          uint64_t tag) {
  return IoSubmitOne(context, IOCB_CMD_PREAD, fd, buffer.data(), buffer.size(),
                     offset, tag);
}

absl::Status IoSubmitWrite(uint64_t context, const FileDescriptor &fd,
                           std::span<const std::byte> data, uint64_t offset,
                           uint64_t tag) {
  return IoSubmitOne(context, IOCB_CMD_PWRITE, fd,
                     const_cast<std::byte *>(data.data()), data.size(), offset,
                     tag);
}

absl::StatusOr<std::vector<IoEvent>> IoGetevents(uint64_t context,
                                                 unsigned min_events,
                                                 unsigned max_events) {
  std::vector<struct io_event> events(max_events);
  auto taken = ::syscall(SYS_io_getevents, context, min_events, max_events,
                         events.data(), nullptr);
  if (taken < 0) return ErrnoToStatus(errno, "io_getevents");
  events.resize(static_cast<size_t>(taken));
  std::vector<IoEvent> finished;
  finished.reserve(events.size());
  for (const struct io_event &event : events) {
    finished.push_back({.tag = event.data, .result = event.res});
  }
  return finished;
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

absl::StatusOr<int64_t> MakeSyscall(
    int64_t number,
    const std::array<SyscallArgument, kSyscallArguments> &args) {
  std::array<uint64_t, kSyscallArguments> values = {};
  std::ranges::transform(
      args, values.begin(), [](const SyscallArgument &argument) {
        if (const uint64_t *value = std::get_if<uint64_t>(&argument)) {
          return *value;
        }
        const FileDescriptor &fd =
            std::get<std::reference_wrapper<const FileDescriptor>>(argument);
        return static_cast<uint64_t>(FdAccess::Get(fd));
      });
  const auto &[first, second, third, fourth, fifth, sixth] = values;
  int64_t result =
      ::syscall(number, first, second, third, fourth, fifth, sixth);
  if (result == -1) {
    return ErrnoToStatus(errno, absl::StrCat("system call ", number));
  }
  return result;
}

absl::StatusOr<size_t> WriteByIoUringWorker(const FileDescriptor &fd,
                                            std::span<const std::byte> data) {
  io_uring_params params = {};
  int raw = static_cast<int>(::syscall(SYS_io_uring_setup, 1, &params));
  if (raw == -1) return ErrnoToStatus(errno, "io_uring_setup");
  FileDescriptor ring = FdAccess::Wrap(raw);
  // Both rings are in one mapping (IORING_FEAT_SINGLE_MMAP, Linux 5.4).
  size_t rings_size =
      std::max(params.sq_off.array + (params.sq_entries * sizeof(uint32_t)),
               params.cq_off.cqes + (params.cq_entries * sizeof(io_uring_cqe)));
  ASSIGN_OR_RETURN(void *rings,
                   syscalls::mmap(nullptr, rings_size, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, ring, IORING_OFF_SQ_RING));
  absl::Cleanup unmap_rings = [&] {
    LogIfFailed(syscalls::munmap(rings, rings_size), "an io_uring's rings");
  };
  size_t entries_size = params.sq_entries * sizeof(io_uring_sqe);
  ASSIGN_OR_RETURN(void *entries,
                   syscalls::mmap(nullptr, entries_size, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, ring, IORING_OFF_SQES));
  absl::Cleanup unmap_entries = [&] {
    LogIfFailed(syscalls::munmap(entries, entries_size),
                "an io_uring's entries");
  };
  io_uring_sqe write = {};
  write.opcode = IORING_OP_WRITE;
  write.flags = IOSQE_ASYNC;
  write.fd = FdAccess::Get(fd);
  write.addr = reinterpret_cast<uintptr_t>(data.data());
  write.len = static_cast<uint32_t>(data.size());
  *static_cast<io_uring_sqe *>(entries) = write;
  std::span<std::byte> bytes =
      SpanOf(static_cast<std::byte *>(rings), rings_size);
  auto word = [bytes](uint32_t offset) {
    return reinterpret_cast<uint32_t *>(&bytes[offset]);
  };
  // The first entry of the array is entry 0; the tail says there is one.
  *word(params.sq_off.array) = 0;
  std::atomic_ref<uint32_t>(*word(params.sq_off.tail))
      .store(1, std::memory_order_release);
  if (::syscall(SYS_io_uring_enter, raw, 1, 1, IORING_ENTER_GETEVENTS, nullptr,
                0) == -1) {
    return ErrnoToStatus(errno, "io_uring_enter");
  }
  if (std::atomic_ref<uint32_t>(*word(params.cq_off.tail))
          .load(std::memory_order_acquire) == 0) {
    return InternalErrorBuilder() << "io_uring_enter returned before the write";
  }
  int32_t result =
      reinterpret_cast<io_uring_cqe *>(&bytes[params.cq_off.cqes])->res;
  if (result < 0) return ErrnoToStatus(-result, "the write of an io_uring");
  return static_cast<size_t>(result);
}

absl::StatusOr<FileDescriptor> PerfEventOpenContextSwitches(pid_t tid) {
  perf_event_attr attr = {};
  attr.size = sizeof(attr);
  attr.type = PERF_TYPE_SOFTWARE;
  attr.config = PERF_COUNT_SW_CONTEXT_SWITCHES;
  attr.sample_period = 1;
  attr.wakeup_events = 1;
  constexpr int kAnyCpu = -1;
  constexpr int kNoGroup = -1;
  int fd = static_cast<int>(::syscall(SYS_perf_event_open, &attr, tid, kAnyCpu,
                                      kNoGroup, PERF_FLAG_FD_CLOEXEC));
  if (fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("perf_event_open(", tid, ")"));
  }
  return FdAccess::Wrap(fd);
}

absl::Status RefuseSyscall(uint32_t number, uint32_t argument, int error,
                           unsigned flags) {
  // The filter reads struct seccomp_data; of a 64-bit argument its low half,
  // which is the first in memory on a little-endian machine.
  static_assert(std::endian::native == std::endian::little);
  constexpr uint32_t kNumberAt = offsetof(struct seccomp_data, nr);
  constexpr uint32_t kArgumentAt = offsetof(struct seccomp_data, args);
  constexpr uint16_t kLoad = BPF_LD | BPF_W | BPF_ABS;
  constexpr uint16_t kIsEqual = BPF_JMP | BPF_JEQ | BPF_K;
  constexpr uint16_t kReturn = BPF_RET | BPF_K;
  constexpr uint8_t kToAllow = 3;  // from the number's comparison
  auto filter = std::to_array<struct sock_filter>({
      {.code = kLoad, .jt = 0, .jf = 0, .k = kNumberAt},
      {.code = kIsEqual, .jt = 0, .jf = kToAllow, .k = number},
      {.code = kLoad, .jt = 0, .jf = 0, .k = kArgumentAt},
      {.code = kIsEqual, .jt = 0, .jf = 1, .k = argument},
      {.code = kReturn,
       .jt = 0,
       .jf = 0,
       .k = SECCOMP_RET_ERRNO | static_cast<uint32_t>(error)},
      {.code = kReturn, .jt = 0, .jf = 0, .k = SECCOMP_RET_ALLOW},
  });
  struct sock_fprog program = {.len = filter.size(), .filter = filter.data()};
  if (::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, flags, &program) != 0) {
    return ErrnoToStatus(errno, "seccomp");
  }
  return absl::OkStatus();
}

absl::Status Reboot(int command) {
  if (::reboot(command) == -1) return ErrnoToStatus(errno, "reboot");
  return absl::OkStatus();
}

absl::StatusOr<int> Klogctl(int type, std::span<char> buffer) {
  int result = ::klogctl(type, buffer.data(), static_cast<int>(buffer.size()));
  if (result == -1) {
    return ErrnoToStatus(errno, absl::StrCat("klogctl(", type, ")"));
  }
  return result;
}

absl::StatusOr<FileDescriptor> EpollCreate1() {
  int fd = ::epoll_create1(EPOLL_CLOEXEC);
  if (fd == -1) return ErrnoToStatus(errno, "epoll_create1");
  return FdAccess::Wrap(fd);
}

absl::Status EpollCtlAddForInput(const FileDescriptor &epoll,
                                 const FileDescriptor &fd) {
  epoll_event event = {.events = EPOLLIN, .data = {.u64 = 0}};
  if (::epoll_ctl(FdAccess::Get(epoll), EPOLL_CTL_ADD, FdAccess::Get(fd),
                  &event) == -1) {
    return ErrnoToStatus(errno, "epoll_ctl(EPOLL_CTL_ADD)");
  }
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

namespace {

// The `size` bytes of data after `header` in its control buffer (cmsg(3)).
std::span<char> ControlData(struct cmsghdr &header, size_t size) {
  return SpanOf(reinterpret_cast<char *>(CMSG_DATA(&header)), size);
}

}  // namespace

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
    std::span<const char> data =
        ControlData(*header, header->cmsg_len - CMSG_LEN(0));
    for (; data.size() >= sizeof(int); data = data.subspan(sizeof(int))) {
      received.fds.push_back(FdAccess::Wrap(Load<int>(data)));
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
    std::span<char> room = ControlData(*header, fds.size() * sizeof(int));
    for (const FileDescriptor *fd : fds) {
      Store(room, FdAccess::Get(*fd));
      room = room.subspan(sizeof(int));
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
  path.copy(address.sun_path, path.size());
  return address;
}

absl::StatusOr<FileDescriptor> UnixStreamSocket() {
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd == -1) return ErrnoToStatus(errno, "socket");
  return FdAccess::Wrap(fd);
}

absl::StatusOr<FileDescriptor> UnixDatagramSocket() {
  int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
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

absl::StatusOr<FileDescriptor> BindUnixDatagram(std::string_view path) {
  ASSIGN_OR_RETURN(sockaddr_un address, UnixAddress(path));
  ASSIGN_OR_RETURN(FileDescriptor socket, UnixDatagramSocket());
  if (::bind(FdAccess::Get(socket), reinterpret_cast<sockaddr *>(&address),
             sizeof address) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("bind(", EscapeBytes(path), ")"));
  }
  return socket;
}

absl::StatusOr<FileDescriptor> ConnectUnixDatagram(std::string_view path) {
  ASSIGN_OR_RETURN(sockaddr_un address, UnixAddress(path));
  ASSIGN_OR_RETURN(FileDescriptor socket, UnixDatagramSocket());
  // An address of the socket's own: bind with the family alone (unix(7),
  // "Autobind feature").
  sockaddr autobind = {};
  autobind.sa_family = AF_UNIX;
  if (::bind(FdAccess::Get(socket), &autobind, sizeof autobind.sa_family) ==
      -1) {
    return ErrnoToStatus(errno, "bind(autobind)");
  }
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
