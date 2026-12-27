// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/syscalls.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <asm-generic/socket.h>
#include <bits/time.h>
#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/openat2.h>
#include <linux/perf_event.h>
#include <linux/prctl.h>
#include <linux/stat.h>
#include <poll.h>
#include <sched.h>
// include-cleaner looks for pthread_sigmask and sigset_t in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/fsuid.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/poll.h>
#include <sys/prctl.h>
#include <sys/quota.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/capability_set.h"
#include "bedrock/clock_reading.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/file_clock.h"
#include "bedrock/ioctl_fuse_backing_open.h"
#include "bedrock/msan.h"
#include "bedrock/poll_timeout.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"

// glibc exports capget(2) and capset(2) but declares them in no header: the
// manpage calls them through syscall(2), and libcap's <sys/capability.h>,
// which declares them like this, is not in the sysroot.
extern "C" int capget(cap_user_header_t header, cap_user_data_t data);
extern "C" int capset(cap_user_header_t header, cap_user_data_t data);

namespace bedrock::syscalls {

absl::Status close(FileDescriptor fd) {
  // Failure of close is not recoverable... we must leak the fd.
  int fd_i = FdAccess::Release(std::move(fd));
  if (::close(fd_i) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("close(", fd_i, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> dup(const FileDescriptor &fd) {
  int new_fd = ::fcntl(FdAccess::Get(fd), F_DUPFD_CLOEXEC, 0);
  if (new_fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("dup(", FdAccess::Get(fd), ")"));
  }
  return FdAccess::Wrap(new_fd);
}

uid_t fsuid() { return static_cast<uid_t>(::setfsuid(static_cast<uid_t>(-1))); }

gid_t fsgid() { return static_cast<gid_t>(::setfsgid(static_cast<gid_t>(-1))); }

absl::Status setfsuid(uid_t uid) {
  if (uid == static_cast<uid_t>(-1)) {
    return ProducedErrnoToStatus(EINVAL, "setfsuid(-1) is not an id");
  }
  ::setfsuid(uid);
  if (fsuid() != uid) {
    return ProducedErrnoToStatus(
        EPERM, absl::StrCat("setfsuid(", uid, ") did not take"));
  }
  return absl::OkStatus();
}

absl::Status setfsgid(gid_t gid) {
  if (gid == static_cast<gid_t>(-1)) {
    return ProducedErrnoToStatus(EINVAL, "setfsgid(-1) is not an id");
  }
  ::setfsgid(gid);
  if (fsgid() != gid) {
    return ProducedErrnoToStatus(
        EPERM, absl::StrCat("setfsgid(", gid, ") did not take"));
  }
  return absl::OkStatus();
}

mode_t umask(mode_t mask) { return ::umask(mask); }

absl::Status setgroups(std::span<const gid_t> groups) {
  if (::syscall(SYS_setgroups, groups.size(), groups.data()) == -1) {
    return ErrnoToStatus(errno, "setgroups");
  }
  return absl::OkStatus();
}

absl::StatusOr<int> getgroups(int size, gid_t *list) {
  int n = ::getgroups(size, list);
  if (n == -1) return ErrnoToStatus(errno, "getgroups");
  return n;
}

namespace {

// The header naming the calling thread, in the 64-bit layout.
__user_cap_header_struct ThisThread() {
  return {.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
}

using CapabilityData =
    std::array<__user_cap_data_struct, _LINUX_CAPABILITY_U32S_3>;

}  // namespace

absl::StatusOr<CapabilitySets> capget() {
  __user_cap_header_struct header = ThisThread();
  CapabilityData data{};
  if (::capget(&header, data.data()) == -1) {
    return ErrnoToStatus(errno, "capget");
  }
  auto join = [](uint32_t low, uint32_t high) {
    return CapabilitySet::FromKernel(uint64_t{high} << 32 | low);
  };
  return CapabilitySets{
      .effective = join(data[0].effective, data[1].effective),
      .permitted = join(data[0].permitted, data[1].permitted),
      .inheritable = join(data[0].inheritable, data[1].inheritable)};
}

absl::Status capset(const CapabilitySets &sets) {
  __user_cap_header_struct header = ThisThread();
  CapabilityData data{};
  for (size_t i = 0; i < data.size(); ++i) {
    size_t shift = 32 * i;
    auto word = [shift](CapabilitySet set) {
      return static_cast<uint32_t>(set.ToKernel() >> shift);
    };
    data[i] = {.effective = word(sets.effective),
               .permitted = word(sets.permitted),
               .inheritable = word(sets.inheritable)};
  }
  if (::capset(&header, data.data()) == -1) {
    return ErrnoToStatus(errno, "capset");
  }
  return absl::OkStatus();
}

template <>
absl::Status prctl<PR_CAPBSET_DROP>(int arg) {
  // prctl(2) reads each argument as a whole register: no int may go in
  // unwidened.
  if (::prctl(PR_CAPBSET_DROP, static_cast<uint64_t>(arg), uint64_t{0},
              uint64_t{0}, uint64_t{0}) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("prctl(PR_CAPBSET_DROP, ", arg, ")"));
  }
  return absl::OkStatus();
}

template <>
absl::Status prctl<PR_SET_PDEATHSIG>(int arg) {
  if (::prctl(PR_SET_PDEATHSIG, static_cast<uint64_t>(arg), uint64_t{0},
              uint64_t{0}, uint64_t{0}) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("prctl(PR_SET_PDEATHSIG, ", arg, ")"));
  }
  return absl::OkStatus();
}

absl::Status unshare(int flags) {
  if (::unshare(flags) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("unshare(", flags, ")"));
  }
  return absl::OkStatus();
}

absl::Status fchdir(const FileDescriptor &fd) {
  if (::fchdir(FdAccess::Get(fd)) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("fchdir(", FdAccess::Get(fd), ")"));
  }
  return absl::OkStatus();
}

absl::Status chroot(std::string_view path) {
  std::string path_str(path);
  if (::chroot(path_str.c_str()) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("chroot(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::Status setns(const FileDescriptor &fd, int nstype) {
  if (::setns(FdAccess::Get(fd), nstype) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("setns(", FdAccess::Get(fd), ", ", nstype, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> open_tree(DirFd dirfd, std::string_view path,
                                         unsigned int flags) {
  int new_fd = ::open_tree(FdAccess::Get(dirfd), std::string(path).c_str(),
                           flags | OPEN_TREE_CLOEXEC);
  if (new_fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("open_tree(", FdAccess::Get(dirfd),
                                             ", ", EscapeBytes(path), ")"));
  }
  return FdAccess::Wrap(new_fd);
}

absl::Status mount_setattr(DirFd dirfd, std::string_view path,
                           unsigned int flags, const struct mount_attr &attr) {
  // glibc's prototype takes a pointer to a mutable struct, which the kernel
  // only copies in (fs/namespace.c:wants_mount_setattr, Linux v6.18).
  // Read, not pinned: the copy below makes a write of it harmless.
  struct mount_attr copy = attr;
  if (::mount_setattr(FdAccess::Get(dirfd), std::string(path).c_str(), flags,
                      &copy, sizeof(copy)) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("mount_setattr(", FdAccess::Get(dirfd), ", ",
                            EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> fspick(DirFd dirfd, std::string_view path,
                                      unsigned int flags) {
  int new_fd = ::fspick(FdAccess::Get(dirfd), std::string(path).c_str(),
                        flags | FSPICK_CLOEXEC);
  if (new_fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("fspick(", FdAccess::Get(dirfd),
                                             ", ", EscapeBytes(path), ")"));
  }
  return FdAccess::Wrap(new_fd);
}

absl::Status fsconfig(const FileDescriptor &fd, unsigned int cmd,
                      std::string_view key) {
  if (::fsconfig(FdAccess::Get(fd), cmd, std::string(key).c_str(), nullptr,
                 0) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("fsconfig(", FdAccess::Get(fd), ", ", cmd, ", ",
                            EscapeBytes(key), ")"));
  }
  return absl::OkStatus();
}

absl::Status fsconfig(const FileDescriptor &fd, unsigned int cmd,
                      std::string_view key, std::string_view value) {
  if (::fsconfig(FdAccess::Get(fd), cmd, std::string(key).c_str(),
                 std::string(value).c_str(), 0) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("fsconfig(", FdAccess::Get(fd), ", ", cmd, ", ",
                            EscapeBytes(key), ", ", EscapeBytes(value), ")"));
  }
  return absl::OkStatus();
}

absl::Status move_mount(DirFd from_dirfd, std::string_view from_path,
                        DirFd to_dirfd, std::string_view to_path,
                        unsigned int flags) {
  if (::move_mount(FdAccess::Get(from_dirfd), std::string(from_path).c_str(),
                   FdAccess::Get(to_dirfd), std::string(to_path).c_str(),
                   flags) == -1) {
    return ErrnoToStatus(
        errno,
        absl::StrCat("move_mount(", FdAccess::Get(from_dirfd), ", ",
                     EscapeBytes(from_path), ", ", FdAccess::Get(to_dirfd),
                     ", ", EscapeBytes(to_path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> fsopen(std::string_view fsname,
                                      unsigned int flags) {
  int new_fd = ::fsopen(std::string(fsname).c_str(), flags | FSOPEN_CLOEXEC);
  if (new_fd == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("fsopen(", EscapeBytes(fsname), ")"));
  }
  return FdAccess::Wrap(new_fd);
}

absl::Status fsconfig(const FileDescriptor &fs_fd, unsigned int cmd) {
  if (::fsconfig(FdAccess::Get(fs_fd), cmd, nullptr, nullptr, 0) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("fsconfig(", FdAccess::Get(fs_fd), ", ", cmd, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> fsmount(const FileDescriptor &fs_fd,
                                       unsigned int flags,
                                       unsigned int attr_flags) {
  int new_fd =
      ::fsmount(FdAccess::Get(fs_fd), flags | FSMOUNT_CLOEXEC, attr_flags);
  if (new_fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("fsmount(", FdAccess::Get(fs_fd),
                                             ", ", attr_flags, ")"));
  }
  return FdAccess::Wrap(new_fd);
}

absl::StatusOr<std::string> mkdtemp(std::string_view pattern) {
  std::string name(pattern);
  if (::mkdtemp(name.data()) == nullptr) {
    return ErrnoToStatus(errno,
                         absl::StrCat("mkdtemp(", EscapeBytes(pattern), ")"));
  }
  return name;
}

absl::StatusOr<FileDescriptor> mkstemp(std::string &pattern) {
  const std::string original = pattern;
  int fd = ::mkostemp(pattern.data(), O_CLOEXEC);
  if (fd == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("mkstemp(", EscapeBytes(original), ")"));
  }
  return FdAccess::Wrap(fd);
}

void sync() { ::sync(); }

absl::Status nanosleep(const struct timespec &duration) {
  if (::nanosleep(&duration, nullptr) == -1) {
    return ErrnoToStatus(errno, "nanosleep");
  }
  return absl::OkStatus();
}

pid_t getpid() { return ::getpid(); }
pid_t getppid() { return ::getppid(); }

pid_t gettid() { return ::gettid(); }

namespace {

absl::StatusOr<int> FcntlStatus(const FileDescriptor &fd, int command,
                                int arg) {
  int rc = ::fcntl(FdAccess::Get(fd), command, arg);
  if (rc == -1) {
    return ErrnoToStatus(errno, absl::StrCat("fcntl(", FdAccess::Get(fd), ")"));
  }
  return rc;
}

}  // namespace

template <>
absl::StatusOr<int> fcntl<F_GETFD>(const FileDescriptor &fd) {
  return FcntlStatus(fd, F_GETFD, 0);
}

template <>
absl::StatusOr<int> fcntl<F_GETFL>(const FileDescriptor &fd) {
  return FcntlStatus(fd, F_GETFL, 0);
}

template <>
absl::Status fcntl<F_SETFL>(const FileDescriptor &fd, int argument) {
  return FcntlStatus(fd, F_SETFL, argument).status();
}

template <>
absl::Status fcntl<F_SETLEASE>(const FileDescriptor &fd, int argument) {
  return FcntlStatus(fd, F_SETLEASE, argument).status();
}

template <>
absl::Status fcntl<F_SETSIG>(const FileDescriptor &fd, int argument) {
  return FcntlStatus(fd, F_SETSIG, argument).status();
}

absl::StatusOr<std::string> realpath(std::string_view path) {
  const std::string path_str(path);
  char *resolved = ::realpath(path_str.c_str(), nullptr);
  if (resolved == nullptr) {
    return ErrnoToStatus(errno,
                         absl::StrCat("realpath(", EscapeBytes(path), ")"));
  }
  std::string result(resolved);
  ::free(resolved);
  return result;
}

absl::StatusOr<struct timespec> clock_gettime(clockid_t clock) {
  struct timespec now{};
  if (::clock_gettime(clock, &now) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("clock_gettime(", clock, ")"));
  }
  return now;
}

absl::StatusOr<struct rlimit> getrlimit(int resource) {
  struct rlimit limit{};
  if (::getrlimit(static_cast<__rlimit_resource_t>(resource), &limit) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("getrlimit(", resource, ")"));
  }
  return limit;
}

absl::Status setrlimit(int resource, const struct rlimit &limit) {
  if (::setrlimit(static_cast<__rlimit_resource_t>(resource), &limit) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("setrlimit(", resource, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<short> poll(const FileDescriptor &fd, short events,
                           int timeout_ms) {
  struct pollfd pfd = {.fd = FdAccess::Get(fd), .events = events, .revents = 0};
  const int n = ::poll(&pfd, 1, timeout_ms);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("poll(", FdAccess::Get(fd), ")"));
  }
  return n == 0 ? static_cast<short>(0) : pfd.revents;
}

absl::StatusOr<int> poll(std::span<PollEntry> fds, absl::Duration timeout) {
  // Not ASSIGN_OR_RETURN, which puts its line number into every binary that
  // polls, //tools:stage among them (poll_timeout.cc).
  absl::StatusOr<int> timeout_ms = PollMilliseconds(timeout);
  if (!timeout_ms.ok()) return timeout_ms.status();
  absl::FixedArray<struct pollfd> polled(fds.size());
  for (size_t i = 0; i < fds.size(); ++i) {
    polled[i] = {.fd = fds[i].fd.has_value() ? FdAccess::Get(*fds[i].fd) : -1,
                 .events = fds[i].events,
                 .revents = 0};
  }
  int n = ::poll(polled.data(), polled.size(), *timeout_ms);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("poll of ", fds.size(), " fds"));
  }
  for (size_t i = 0; i < fds.size(); ++i) fds[i].revents = polled[i].revents;
  return n;
}

absl::StatusOr<FileDescriptor> pidfd_open(pid_t pid) {
  int fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
  if (fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("pidfd_open(", pid, ")"));
  }
  return FdAccess::Wrap(fd);
}

absl::Status pidfd_send_signal(const FileDescriptor &pidfd, int sig) {
  if (::syscall(SYS_pidfd_send_signal, FdAccess::Get(pidfd), sig, nullptr, 0) ==
      -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("pidfd_send_signal(", FdAccess::Get(pidfd), ", ",
                            sig, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> pidfd_getfd(const FileDescriptor &pidfd,
                                           int targetfd) {
  int fd = static_cast<int>(
      ::syscall(SYS_pidfd_getfd, FdAccess::Get(pidfd), targetfd, 0));
  if (fd == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("pidfd_getfd(", FdAccess::Get(pidfd), ", ",
                            targetfd, ")"));
  }
  return FdAccess::Wrap(fd);
}

absl::StatusOr<size_t> process_vm_readv(pid_t pid, std::span<char> local,
                                        uint64_t remote) {
  struct iovec local_iov = {.iov_base = local.data(), .iov_len = local.size()};
  // The remote address is the other task's: a number here, never
  // dereferenced by this process, carried in the iovec's pointer type.
  static_assert(sizeof(void *) == sizeof(remote));
  struct iovec remote_iov = {.iov_base = std::bit_cast<void *>(remote),
                             .iov_len = local.size()};
  ssize_t n = ::process_vm_readv(pid, &local_iov, 1, &remote_iov, 1, 0);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("process_vm_readv(", pid, ", ",
                                             remote, ", ", local.size(), ")"));
  }
  return static_cast<size_t>(n);
}

absl::StatusOr<FileDescriptor> perf_event_open(struct perf_event_attr attr,
                                               pid_t tid) {
  attr.size = sizeof(attr);
  constexpr int kAnyCpu = -1;
  constexpr int kNoGroup = -1;
  int fd = static_cast<int>(::syscall(SYS_perf_event_open, &attr, tid, kAnyCpu,
                                      kNoGroup, PERF_FLAG_FD_CLOEXEC));
  if (fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("perf_event_open(", tid, ")"));
  }
  return FdAccess::Wrap(fd);
}

size_t page_size() {
  // sysconf(3) fails (-1, EINVAL) only for a name it does not know, which
  // _SC_PAGESIZE is not.
  return static_cast<size_t>(::sysconf(_SC_PAGESIZE));
}

absl::StatusOr<struct utsname> uname() {
  struct utsname names = {};
  if (::uname(&names) == -1) return ErrnoToStatus(errno, "uname");
  return names;
}

absl::Status pthread_sigmask(int how, const sigset_t &set) {
  int rc = ::pthread_sigmask(how, &set, nullptr);
  if (rc != 0) {
    return ErrnoToStatus(rc, absl::StrCat("pthread_sigmask(", how, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<sigset_t> pthread_sigmask_old(int how, const sigset_t &set) {
  sigset_t old;
  int rc = ::pthread_sigmask(how, &set, &old);
  if (rc != 0) {
    return ErrnoToStatus(rc, absl::StrCat("pthread_sigmask(", how, ")"));
  }
  return old;
}

absl::StatusOr<FileDescriptor> signalfd(const sigset_t &mask) {
  int fd = ::signalfd(-1, &mask, SFD_CLOEXEC);
  if (fd == -1) return ErrnoToStatus(errno, "signalfd");
  return FdAccess::Wrap(fd);
}

absl::StatusOr<int> signalfd_read(const FileDescriptor &fd) {
  struct signalfd_siginfo info = {};
  ssize_t n = ::read(FdAccess::Get(fd), &info, sizeof(info));
  if (n == -1) return ErrnoToStatus(errno, "signalfd read");
  // A signalfd reads whole structures only (fs/signalfd.c:signalfd_read_iter,
  // which fails a buffer smaller than one with EINVAL).
  // Read, not pinned: a shorter read would be the error below, not a wrong
  // signal.
  RET_CHECK_EQ(n, static_cast<ssize_t>(sizeof(info)));
  return static_cast<int>(info.ssi_signo);
}

absl::Status sigaction(int sig, SignalHandler handler) {
  struct sigaction action = {};
  action.sa_handler = handler;
  // sigemptyset(3) fails only for a null set.
  sigemptyset(&action.sa_mask);
  if (::sigaction(sig, &action, nullptr) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("sigaction(", sig, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<SignalHandler> sigaction_handler(int sig) {
  struct sigaction action = {};
  if (::sigaction(sig, nullptr, &action) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("sigaction(", sig, ")"));
  }
  return action.sa_handler;
}

absl::Status setresuid(uid_t real, uid_t effective, uid_t saved) {
  if (::setresuid(real, effective, saved) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("setresuid(", real, ", ",
                                             effective, ", ", saved, ")"));
  }
  return absl::OkStatus();
}

absl::Status setresgid(gid_t real, gid_t effective, gid_t saved) {
  if (::setresgid(real, effective, saved) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("setresgid(", real, ", ",
                                             effective, ", ", saved, ")"));
  }
  return absl::OkStatus();
}

absl::Status setresuid_of_this_thread(uid_t real, uid_t effective,
                                      uid_t saved) {
  if (::syscall(SYS_setresuid, real, effective, saved) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("setresuid(", real, ", ",
                                             effective, ", ", saved, ")"));
  }
  return absl::OkStatus();
}

absl::Status setresgid_of_this_thread(gid_t real, gid_t effective,
                                      gid_t saved) {
  if (::syscall(SYS_setresgid, real, effective, saved) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("setresgid(", real, ", ",
                                             effective, ", ", saved, ")"));
  }
  return absl::OkStatus();
}

uid_t getuid() { return ::getuid(); }
uid_t geteuid() { return ::geteuid(); }
gid_t getgid() { return ::getgid(); }
gid_t getegid() { return ::getegid(); }

absl::StatusOr<pid_t> setsid() {
  const pid_t group = ::setsid();
  if (group == -1) return ErrnoToStatus(errno, "setsid");
  return group;
}

absl::Status chdir(std::string_view path) {
  const std::string path_str(path);
  if (::chdir(path_str.c_str()) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("chdir(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> getcwd() {
  char *cwd = ::getcwd(nullptr, 0);
  if (cwd == nullptr) return ErrnoToStatus(errno, "getcwd");
  std::string result(cwd);
  ::free(cwd);
  return result;
}

absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> socketpair(
    int domain, int type, int protocol) {
  int fds[2];
  if (::socketpair(domain, type | SOCK_CLOEXEC, protocol, fds) == -1) {
    return ErrnoToStatus(errno, "socketpair");
  }
  return std::make_pair(FdAccess::Wrap(fds[0]), FdAccess::Wrap(fds[1]));
}

absl::StatusOr<size_t> send(const FileDescriptor &fd, const void *buf,
                            size_t count, int flags) {
  const ssize_t n = ::send(FdAccess::Get(fd), buf, count, flags);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("send(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(n);
}

namespace {

// The `size` bytes of data after `header` in its control buffer (cmsg(3)).
std::span<char> ControlData(struct cmsghdr &header, size_t size) {
  return SpanOf(reinterpret_cast<char *>(CMSG_DATA(&header)), size);
}

// The descriptors that `header`, of type SCM_RIGHTS, carries: `fds` owns them.
void TakeDescriptors(struct cmsghdr &header, std::vector<FileDescriptor> &fds) {
  std::span<const char> data =
      ControlData(header, header.cmsg_len - CMSG_LEN(0));
  for (; data.size() >= sizeof(int); data = data.subspan(sizeof(int))) {
    fds.push_back(FdAccess::Wrap(Load<int>(data)));
  }
}

}  // namespace

absl::StatusOr<ReceivedMessage> recvmsg(const FileDescriptor &socket,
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
    if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS) {
      TakeDescriptors(*header, received.fds);
    }
  }
  // Owned already, so that a refusal closes them. The control buffer is
  // padded to alignment, so it can hold one more descriptor than asked for
  // (CMSG_SPACE(4) == CMSG_SPACE(8)).
  if ((message.msg_flags & MSG_CTRUNC) != 0 || received.fds.size() > max_fds) {
    return DataLossErrorBuilder()
           << "more than " << max_fds << " descriptors were sent";
  }
  return received;
}

absl::StatusOr<size_t> sendmsg(const FileDescriptor &socket,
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

absl::StatusOr<size_t> read(const FileDescriptor &fd, void *buf, size_t count) {
  const ssize_t n = ::read(FdAccess::Get(fd), buf, count);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("read(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(n);
}

absl::StatusOr<size_t> readv(const FileDescriptor &fd, const struct iovec *iov,
                             int iovcnt) {
  ssize_t n = ::readv(FdAccess::Get(fd), iov, iovcnt);
  if (n == -1) {
    return ErrnoToStatus(errno, absl::StrCat("readv(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(n);
}

absl::StatusOr<FileDescriptor> open(std::string_view path, int flags,
                                    mode_t mode) {
  std::string path_str(path);
  int fd = ::open(path_str.c_str(), flags | O_CLOEXEC, mode);
  if (fd == -1) {
    return ErrnoToStatus(errno, absl::StrCat("open(", EscapeBytes(path), ")"));
  }
  return FdAccess::Wrap(fd);
}

absl::Status mkdir(std::string_view path, mode_t mode) {
  std::string path_str(path);
  if (::mkdir(path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("mkdir(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::Status unlink(std::string_view path) {
  std::string path_str(path);
  if (::unlink(path_str.c_str()) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("unlink(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<struct stat> stat(std::string_view path) {
  std::string path_str(path);
  struct stat buf{};
  if (::stat(path_str.c_str(), &buf) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("stat(", EscapeBytes(path), ")"));
  }
  return buf;
}

absl::Status symlink(std::string_view target, std::string_view linkpath) {
  std::string target_str(target);
  std::string linkpath_str(linkpath);
  if (::symlink(target_str.c_str(), linkpath_str.c_str()) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("symlink(", EscapeBytes(target),
                                             ", ", EscapeBytes(linkpath), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> readlink(std::string_view path) {
  std::string path_str(path);
  // The size of a target symlink(2) can make (syscalls.h).
  absl::FixedArray<char> target(PATH_MAX);
  ssize_t n = ::readlink(path_str.c_str(), target.data(), target.size());
  if (n == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("readlink(", EscapeBytes(path), ")"));
  }
  return std::string(target.data(), static_cast<size_t>(n));
}

absl::Status chmod(std::string_view path, mode_t mode) {
  std::string path_str(path);
  if (::chmod(path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("chmod(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::Status rename(std::string_view from, std::string_view to) {
  std::string from_str(from);
  std::string to_str(to);
  if (::rename(from_str.c_str(), to_str.c_str()) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("rename(", EscapeBytes(from), ", ",
                                             EscapeBytes(to), ")"));
  }
  return absl::OkStatus();
}

absl::Status rmdir(std::string_view path) {
  std::string path_str(path);
  if (::rmdir(path_str.c_str()) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("rmdir(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<struct statfs> statfs(std::string_view path) {
  std::string path_str(path);
  struct statfs buf{};
  if (::statfs(path_str.c_str(), &buf) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("statfs(", EscapeBytes(path), ")"));
  }
  return buf;
}

absl::StatusOr<void *> mmap(void *addr, size_t length, int prot, int flags,
                            const FileDescriptor &fd, off_t offset) {
  void *mapped = ::mmap(addr, length, prot, flags, FdAccess::Get(fd), offset);
  if (mapped == MAP_FAILED) {
    return ErrnoToStatus(errno, absl::StrCat("mmap(", FdAccess::Get(fd), ")"));
  }
  return mapped;
}

absl::Status munmap(void *addr, size_t length) {
  if (::munmap(addr, length) == -1) return ErrnoToStatus(errno, "munmap");
  return absl::OkStatus();
}

absl::Status mincore(void *addr, size_t length, unsigned char *vec) {
  if (::mincore(addr, length, vec) == -1) {
    return ErrnoToStatus(errno, "mincore");
  }
  return absl::OkStatus();
}

absl::Status msync(void *addr, size_t length, int flags) {
  if (::msync(addr, length, flags) == -1) return ErrnoToStatus(errno, "msync");
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> inotify_init1(int flags) {
  int fd = ::inotify_init1(flags | IN_CLOEXEC);
  if (fd == -1) return ErrnoToStatus(errno, "inotify_init1");
  return FdAccess::Wrap(fd);
}

absl::StatusOr<int> inotify_add_watch(const FileDescriptor &fd,
                                      std::string_view path, uint32_t mask) {
  std::string path_str(path);
  int wd = ::inotify_add_watch(FdAccess::Get(fd), path_str.c_str(), mask);
  if (wd == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("inotify_add_watch(", EscapeBytes(path), ")"));
  }
  return wd;
}

absl::Status inotify_rm_watch(const FileDescriptor &fd, int wd) {
  if (::inotify_rm_watch(FdAccess::Get(fd), wd) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("inotify_rm_watch(", wd, ")"));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> eventfd(unsigned int initval) {
  int fd = ::eventfd(initval, EFD_CLOEXEC | EFD_NONBLOCK);
  if (fd == -1) return ErrnoToStatus(errno, "eventfd");
  return FdAccess::Wrap(fd);
}

absl::StatusOr<uint64_t> eventfd_read(const FileDescriptor &fd) {
  eventfd_t value = 0;
  if (::eventfd_read(FdAccess::Get(fd), &value) == -1) {
    return ErrnoToStatus(errno, "eventfd_read");
  }
  return value;
}

absl::Status eventfd_write(const FileDescriptor &fd, uint64_t value) {
  if (::eventfd_write(FdAccess::Get(fd), value) == -1) {
    return ErrnoToStatus(errno, "eventfd_write");
  }
  return absl::OkStatus();
}

absl::StatusOr<int> call_with_fd(const FileDescriptor &fd,
                                 absl::FunctionRef<int(int)> call,
                                 std::string_view what) {
  int rc = call(FdAccess::Get(fd));
  if (rc == -1) return ErrnoToStatus(errno, what);
  return rc;
}

absl::StatusOr<FileDescriptor> openat(DirFd dirfd, std::string_view pathname,
                                      int flags, mode_t mode) {
  int new_fd = ::openat(FdAccess::Get(dirfd), std::string(pathname).c_str(),
                        flags | O_CLOEXEC, mode);
  if (new_fd == -1) {
    return ErrnoToStatus(errno,
                         absl::StrFormat("openat(%d, %s)", FdAccess::Get(dirfd),
                                         EscapeBytes(pathname)));
  }
  return FdAccess::Wrap(new_fd);
}

absl::StatusOr<FileDescriptor> openat2(DirFd dirfd, std::string_view pathname,
                                       int flags, uint64_t resolve) {
  struct open_how how = {.flags = static_cast<uint64_t>(flags | O_CLOEXEC),
                         .mode = 0,
                         .resolve = resolve};
  int64_t new_fd = ::syscall(SYS_openat2, FdAccess::Get(dirfd),
                             std::string(pathname).c_str(), &how, sizeof(how));
  if (new_fd == -1) {
    return ErrnoToStatus(
        errno, absl::StrFormat("openat2(%d, %s)", FdAccess::Get(dirfd),
                               EscapeBytes(pathname)));
  }
  return FdAccess::Wrap(static_cast<int>(new_fd));
}

absl::StatusOr<struct statvfs> fstatvfs(const FileDescriptor &fd) {
  struct statvfs buf{};
  int ret = ::fstatvfs(FdAccess::Get(fd), &buf);
  if (ret == -1) return ErrnoToStatus(errno, "fstatvfs");
  return buf;
}

absl::StatusOr<struct stat> fstat(const FileDescriptor &fd) {
  struct stat buf{};
  int ret = ::fstat(FdAccess::Get(fd), &buf);
  if (ret == -1) return ErrnoToStatus(errno, "fstat");
  return buf;
}

absl::StatusOr<struct stat> fstatat(DirFd dirfd, std::string_view pathname,
                                    int flags) {
  std::string pathname_str(pathname);
  struct stat buf{};
  int ret = ::fstatat(FdAccess::Get(dirfd), pathname_str.c_str(), &buf, flags);
  if (ret == -1) return ErrnoToStatus(errno, "fstatat");
  return buf;
}

absl::Status faccessat(DirFd dirfd, std::string_view pathname, int mode,
                       int flags) {
  if (::faccessat(FdAccess::Get(dirfd), std::string(pathname).c_str(), mode,
                  flags) != 0) {
    return ErrnoToStatus(errno, "faccessat");
  }
  return absl::OkStatus();
}

absl::Status name_to_handle_at(DirFd dirfd, std::string_view pathname,
                               file_handle &handle, int &mount_id, int flags) {
  int rc =
      ::name_to_handle_at(FdAccess::Get(dirfd), std::string(pathname).c_str(),
                          &handle, &mount_id, flags);
  if (rc != 0) {
    return ErrnoToStatus(
        errno, absl::StrFormat("name_to_handle_at(%d, %s)",
                               FdAccess::Get(dirfd), EscapeBytes(pathname)));
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> open_by_handle_at(const FileDescriptor &mount_fd,
                                                 const file_handle &handle,
                                                 int flags) {
  int new_fd = ::open_by_handle_at(FdAccess::Get(mount_fd),
                                   const_cast<file_handle *>(&handle),
                                   flags | O_CLOEXEC);
  if (new_fd == -1) return ErrnoToStatus(errno, "open_by_handle_at");
  return FdAccess::Wrap(new_fd);
}

absl::StatusOr<ssize_t> getdents64(const FileDescriptor &fd, void *dirp,
                                   size_t count) {
  ssize_t nb = ::syscall(SYS_getdents64, FdAccess::Get(fd), dirp, count);
  if (nb < 0) return ErrnoToStatus(errno, "getdents64");
  KernelWrote(dirp, static_cast<size_t>(nb));
  return nb;
}

absl::StatusOr<off_t> lseek(const FileDescriptor &fd, off_t offset,
                            int whence) {
  off_t rc = ::lseek(FdAccess::Get(fd), offset, whence);
  if (rc == static_cast<off_t>(-1)) return ErrnoToStatus(errno, "lseek");
  return rc;
}

absl::StatusOr<struct statx> statx(DirFd dirfd, std::string_view path,
                                   int flags, unsigned int mask) {
  std::string path_str(path);
  struct statx buf{};
  int ret = ::statx(FdAccess::Get(dirfd), path_str.c_str(), flags, mask, &buf);
  if (ret == -1) return ErrnoToStatus(errno, "statx");
  return buf;
}

absl::StatusOr<struct statfs> fstatfs(const FileDescriptor &fd) {
  struct statfs buf{};
  int ret = ::fstatfs(FdAccess::Get(fd), &buf);
  if (ret == -1) return ErrnoToStatus(errno, "fstatfs");
  return buf;
}

absl::StatusOr<size_t> readlinkat(DirFd dirfd, std::string_view path, char *buf,
                                  size_t size) {
  std::string path_str(path);
  ssize_t nbytes =
      ::readlinkat(FdAccess::Get(dirfd), path_str.c_str(), buf, size);
  if (nbytes == -1) return ErrnoToStatus(errno, "readlinkat");
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> fgetxattr(const FileDescriptor &fd,
                                 std::string_view name, void *value,
                                 size_t size) {
  std::string name_str(name);
  ssize_t nbytes =
      ::fgetxattr(FdAccess::Get(fd), name_str.c_str(), value, size);
  if (nbytes == -1) return ErrnoToStatus(errno, "fgetxattr");
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> flistxattr(const FileDescriptor &fd, char *list,
                                  size_t size) {
  ssize_t nbytes = ::flistxattr(FdAccess::Get(fd), list, size);
  if (nbytes == -1) return ErrnoToStatus(errno, "flistxattr");
  return static_cast<size_t>(nbytes);
}

absl::Status fsetxattr(const FileDescriptor &fd, std::string_view name,
                       std::span<const uint8_t> value, int flags) {
  std::string name_str(name);
  if (::fsetxattr(FdAccess::Get(fd), name_str.c_str(), value.data(),
                  value.size(), flags) == -1) {
    return ErrnoToStatus(errno, "fsetxattr");
  }
  return absl::OkStatus();
}

absl::Status fremovexattr(const FileDescriptor &fd, std::string_view name) {
  std::string name_str(name);
  if (::fremovexattr(FdAccess::Get(fd), name_str.c_str()) == -1) {
    return ErrnoToStatus(errno, "fremovexattr");
  }
  return absl::OkStatus();
}

absl::StatusOr<size_t> getxattr(std::string_view path, std::string_view name,
                                void *value, size_t size) {
  const std::string path_str(path);
  const std::string name_str(name);
  ssize_t nbytes = ::getxattr(path_str.c_str(), name_str.c_str(), value, size);
  if (nbytes == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("getxattr(", path, ", ", EscapeBytes(name), ")"));
  }
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> listxattr(std::string_view path, char *list,
                                 size_t size) {
  const std::string path_str(path);
  ssize_t nbytes = ::listxattr(path_str.c_str(), list, size);
  if (nbytes == -1) {
    return ErrnoToStatus(errno, absl::StrCat("listxattr(", path, ")"));
  }
  return static_cast<size_t>(nbytes);
}

absl::Status setxattr(std::string_view path, std::string_view name,
                      std::span<const uint8_t> value, int flags) {
  const std::string path_str(path);
  const std::string name_str(name);
  if (::setxattr(path_str.c_str(), name_str.c_str(), value.data(), value.size(),
                 flags) == -1) {
    return ErrnoToStatus(
        errno, absl::StrCat("setxattr(", path, ", ", EscapeBytes(name), ")"));
  }
  return absl::OkStatus();
}

absl::Status removexattr(std::string_view path, std::string_view name) {
  const std::string path_str(path);
  const std::string name_str(name);
  if (::removexattr(path_str.c_str(), name_str.c_str()) == -1) {
    return ErrnoToStatus(errno, absl::StrCat("removexattr(", path, ", ",
                                             EscapeBytes(name), ")"));
  }
  return absl::OkStatus();
}

absl::Status fchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                      int flags) {
  const std::string path_str(path);
  if (::fchmodat(FdAccess::Get(dirfd), path_str.c_str(), mode, flags) == -1) {
    return ErrnoToStatus(
        errno, absl::StrFormat("fchmodat(%d, %s)", FdAccess::Get(dirfd),
                               EscapeBytes(path)));
  }
  return absl::OkStatus();
}

absl::Status fchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                       int flags) {
  std::string path_str(path);
  if (::syscall(SYS_fchmodat2, FdAccess::Get(dirfd), path_str.c_str(), mode,
                flags) == -1) {
    return ErrnoToStatus(
        errno, absl::StrFormat("fchmodat2(%d, %s)", FdAccess::Get(dirfd),
                               EscapeBytes(path)));
  }
  return absl::OkStatus();
}

absl::Status utimensat(DirFd dirfd, std::string_view path,
                       const struct timespec times[2], int flags) {
  const std::string path_str(path);
  if (::utimensat(FdAccess::Get(dirfd), path_str.c_str(), times, flags) == -1) {
    return ErrnoToStatus(
        errno, absl::StrFormat("utimensat(%d, %s)", FdAccess::Get(dirfd),
                               EscapeBytes(path)));
  }
  return absl::OkStatus();
}

absl::Status linkat(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                    std::string_view newpath, int flags) {
  std::string oldpath_str(oldpath);
  std::string newpath_str(newpath);
  if (::linkat(FdAccess::Get(olddirfd), oldpath_str.c_str(),
               FdAccess::Get(newdirfd), newpath_str.c_str(), flags) == -1) {
    return ErrnoToStatus(errno, "linkat");
  }
  return absl::OkStatus();
}

absl::Status unlinkat(DirFd dirfd, std::string_view path, int flags) {
  std::string path_str(path);
  if (::unlinkat(FdAccess::Get(dirfd), path_str.c_str(), flags) == -1) {
    return ErrnoToStatus(errno, "unlinkat");
  }
  return absl::OkStatus();
}

absl::Status renameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                       std::string_view newpath, unsigned int flags) {
  std::string oldpath_str(oldpath);
  std::string newpath_str(newpath);
  if (::renameat2(FdAccess::Get(olddirfd), oldpath_str.c_str(),
                  FdAccess::Get(newdirfd), newpath_str.c_str(), flags) == -1) {
    return ErrnoToStatus(errno, "renameat2");
  }
  return absl::OkStatus();
}

absl::Status mkdirat(DirFd dirfd, std::string_view path, mode_t mode) {
  std::string path_str(path);
  if (::mkdirat(FdAccess::Get(dirfd), path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno, "mkdirat");
  }
  return absl::OkStatus();
}

absl::Status mknodat(DirFd dirfd, std::string_view path, mode_t mode,
                     dev_t dev) {
  std::string path_str(path);
  if (::mknodat(FdAccess::Get(dirfd), path_str.c_str(), mode, dev) == -1) {
    return ErrnoToStatus(errno, "mknodat");
  }
  return absl::OkStatus();
}

absl::Status symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath) {
  std::string target_str(target);
  std::string linkpath_str(linkpath);
  if (::symlinkat(target_str.c_str(), FdAccess::Get(newdirfd),
                  linkpath_str.c_str()) == -1) {
    return ErrnoToStatus(errno, "symlinkat");
  }
  return absl::OkStatus();
}

absl::Status fchmod(const FileDescriptor &fd, mode_t mode) {
  if (::fchmod(FdAccess::Get(fd), mode) == -1) {
    return ErrnoToStatus(errno, "fchmod");
  }
  return absl::OkStatus();
}

absl::Status fchownat(DirFd dirfd, std::string_view path, uid_t owner,
                      gid_t group, int flags) {
  std::string path_str(path);
  if (::fchownat(FdAccess::Get(dirfd), path_str.c_str(), owner, group, flags) ==
      -1) {
    return ErrnoToStatus(errno, "fchownat");
  }
  return absl::OkStatus();
}

absl::Status futimens(const FileDescriptor &fd,
                      const struct timespec times[2]) {
  if (::futimens(FdAccess::Get(fd), times) == -1) {
    return ErrnoToStatus(errno, "futimens");
  }
  return absl::OkStatus();
}

absl::Status ftruncate(const FileDescriptor &fd, off_t length) {
  if (::ftruncate(FdAccess::Get(fd), length) == -1) {
    return ErrnoToStatus(errno, "ftruncate");
  }
  return absl::OkStatus();
}

absl::Status truncate(std::string_view path, off_t length) {
  std::string path_str(path);
  if (::truncate(path_str.c_str(), length) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrFormat("truncate(%s)", EscapeBytes(path)));
  }
  return absl::OkStatus();
}

absl::Status fsync(const FileDescriptor &fd) {
  if (::fsync(FdAccess::Get(fd)) == -1) {
    return ErrnoToStatus(errno, "fsync");
  }
  return absl::OkStatus();
}

absl::Status fdatasync(const FileDescriptor &fd) {
  if (::fdatasync(FdAccess::Get(fd)) == -1) {
    return ErrnoToStatus(errno, "fdatasync");
  }
  return absl::OkStatus();
}

absl::Status syncfs(const FileDescriptor &fd) {
  if (::syncfs(FdAccess::Get(fd)) == -1) {
    return ErrnoToStatus(errno, "syncfs");
  }
  return absl::OkStatus();
}

absl::Status sync_file_range(const FileDescriptor &fd, int64_t offset,
                             int64_t nbytes, unsigned int flags) {
  if (::sync_file_range(FdAccess::Get(fd), offset, nbytes, flags) == -1) {
    return ErrnoToStatus(errno, "sync_file_range");
  }
  return absl::OkStatus();
}

namespace {

// Puts in `result` what statmount(2) says of the mount `mnt_id`, asked for
// `param`. (A struct with a flexible array is in no StatusOr.)
absl::Status Statmount(uint64_t mnt_id, uint64_t param,
                       struct statmount &result) {
  struct mnt_id_req request = {.size = MNT_ID_REQ_SIZE_VER0,
                               .mnt_ns_fd = 0,
                               .mnt_id = mnt_id,
                               .param = param,
                               .mnt_ns_id = 0};
  if (::syscall(SYS_statmount, &request, &result, sizeof(result), 0) == -1) {
    return ErrnoToStatus(errno, "statmount");
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<uint32_t> statmount_sb_flags(uint64_t mnt_id) {
  struct statmount result = {};
  RETURN_IF_ERROR(Statmount(mnt_id, STATMOUNT_SB_BASIC, result));
  // (Every kernel with statmount gives STATMOUNT_SB_BASIC when asked for it:
  // statmount_lazytime_test.)
  return result.sb_flags;
}

absl::StatusOr<uint64_t> statmount_mnt_attr(uint64_t mnt_id) {
  struct statmount result = {};
  RETURN_IF_ERROR(Statmount(mnt_id, STATMOUNT_MNT_BASIC, result));
  return result.mnt_attr;
}

namespace {

// What struct statmount has since Linux 6.15 (include/uapi/linux/mount.h), and
// dcfs's kernel headers, 6.12's, do not.
// Pinned: MountIdFactsTest.TheKernelShowsAMountsMapsSince615
constexpr size_t kBeforeIdMaps = 136;
constexpr size_t kAfterIdMaps = 344;
constexpr uint64_t kStatmountUidMap = 0x2000;
constexpr uint64_t kStatmountGidMap = 0x4000;
struct StatmountIdMaps {
  uint64_t size_and_options;
  uint64_t mask;  // what the kernel filled in
  std::array<uint8_t, kBeforeIdMaps> between;
  uint32_t uid_count;
  uint32_t uid_offset;  // in the strings after the struct
  uint32_t gid_count;
  uint32_t gid_offset;
  std::array<uint8_t, kAfterIdMaps> after;
};
static_assert(sizeof(StatmountIdMaps) == sizeof(struct statmount));

// The first `count` strings of `text`, each ended by a NUL, with commas
// between.
std::string JoinStrings(std::string_view text, uint32_t count) {
  std::string joined;
  for (uint32_t i = 0; i < count; ++i) {
    size_t length = text.find('\0');
    absl::StrAppend(&joined, i == 0 ? "" : ",", text.substr(0, length));
    text.remove_prefix(length + 1);
  }
  return joined;
}

}  // namespace

absl::StatusOr<std::optional<std::string>> statmount_id_maps(uint64_t mnt_id) {
  // A map has at most 340 lines (UID_GID_MAP_MAX_EXTENTS,
  // include/linux/user_namespace.h), each of three numbers of 10 digits, and
  // three characters between and after them.
  // Read, not pinned: were there more, the call would fail with EOVERFLOW, and
  // the start with it.
  constexpr size_t kMostLines = 340;
  constexpr size_t kMostLine = 33;
  constexpr size_t kMostText = 2 * kMostLines * kMostLine;
  struct Answer {
    StatmountIdMaps maps;
    std::array<char, kMostText> text;
  };
  auto answer = std::make_unique<Answer>();
  struct mnt_id_req request = {.size = MNT_ID_REQ_SIZE_VER0,
                               .mnt_ns_fd = 0,
                               .mnt_id = mnt_id,
                               .param = kStatmountUidMap | kStatmountGidMap,
                               .mnt_ns_id = 0};
  if (::syscall(SYS_statmount, &request, answer.get(), sizeof(Answer), 0) ==
      -1) {
    return ErrnoToStatus(errno, "statmount");
  }
  const StatmountIdMaps &maps = answer->maps;
  if ((maps.mask & request.param) != request.param) return std::nullopt;
  std::string_view text(answer->text.data(), answer->text.size());
  return absl::StrCat(
      "uid ", JoinStrings(text.substr(maps.uid_offset), maps.uid_count),
      ";gid ", JoinStrings(text.substr(maps.gid_offset), maps.gid_count));
}

absl::Status fallocate(const FileDescriptor &fd, int mode, off_t offset,
                       off_t len) {
  if (::fallocate(FdAccess::Get(fd), mode, offset, len) == -1) {
    return ErrnoToStatus(errno, "fallocate");
  }
  return absl::OkStatus();
}

absl::StatusOr<size_t> copy_file_range(const FileDescriptor &fd_in,
                                       off_t off_in,
                                       const FileDescriptor &fd_out,
                                       off_t off_out, size_t len,
                                       unsigned int flags) {
  loff_t in = off_in;
  loff_t out = off_out;
  ssize_t nbytes = ::copy_file_range(FdAccess::Get(fd_in), &in,
                                     FdAccess::Get(fd_out), &out, len, flags);
  if (nbytes == -1) return ErrnoToStatus(errno, "copy_file_range");
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> pread(const FileDescriptor &fd, void *buf, size_t count,
                             off_t offset) {
  ssize_t nbytes = ::pread(FdAccess::Get(fd), buf, count, offset);
  if (nbytes == -1) {
    return ErrnoToStatus(errno, "pread");
  }
  return nbytes;
}

absl::StatusOr<size_t> preadv(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt, off_t offset) {
  ssize_t nbytes = ::preadv(FdAccess::Get(fd), iov, iovcnt, offset);
  if (nbytes == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("preadv(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> pwrite(const FileDescriptor &fd, const void *buf,
                              size_t count, off_t offset) {
  ssize_t nbytes = ::pwrite(FdAccess::Get(fd), buf, count, offset);
  if (nbytes == -1) {
    return ErrnoToStatus(errno, "pwrite");
  }
  return nbytes;
}

absl::StatusOr<size_t> pwritev(const FileDescriptor &fd,
                               const struct iovec *iov, int iovcnt,
                               off_t offset) {
  ssize_t nbytes = ::pwritev(FdAccess::Get(fd), iov, iovcnt, offset);
  if (nbytes == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("pwritev(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(nbytes);
}

absl::StatusOr<size_t> pwritev2(const FileDescriptor &fd,
                                std::span<const struct iovec> iov, off_t offset,
                                int flags) {
  ssize_t nbytes = ::pwritev2(FdAccess::Get(fd), iov.data(),
                              static_cast<int>(iov.size()), offset, flags);
  if (nbytes == -1) {
    return ErrnoToStatus(errno, "pwritev2");
  }
  return nbytes;
}

absl::StatusOr<size_t> write(const FileDescriptor &fd, const void *buf,
                             size_t count) {
  ssize_t nbytes = ::write(FdAccess::Get(fd), buf, count);
  if (nbytes == -1) {
    return ErrnoToStatus(errno, "write");
  }
  return nbytes;
}

absl::StatusOr<size_t> writev(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt) {
  ssize_t nbytes = ::writev(FdAccess::Get(fd), iov, iovcnt);
  if (nbytes == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("writev(", FdAccess::Get(fd), ")"));
  }
  return static_cast<size_t>(nbytes);
}

absl::Status mount(const char *source, std::string_view target,
                   const char *fstype, unsigned long flags, const void *data) {
  const std::string target_str(target);
  if (::mount(source, target_str.c_str(), fstype, flags, data) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("mount(", EscapeBytes(target), ")"));
  }
  return absl::OkStatus();
}

absl::Status umount2(std::string_view target, int flags) {
  const std::string target_str(target);
  if (::umount2(target_str.c_str(), flags) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("umount2(", EscapeBytes(target), ")"));
  }
  return absl::OkStatus();
}

absl::Status quotactl(int cmd, std::optional<std::string_view> special, int id,
                      void *addr) {
  std::string special_str(special.value_or(""));
  const char *path = special.has_value() ? special_str.c_str() : nullptr;
  if (::quotactl(cmd, path, id, static_cast<caddr_t>(addr)) == -1) {
    return ErrnoToStatus(errno, "quotactl");
  }
  return absl::OkStatus();
}

std::string FuseDeviceOption(const FileDescriptor &device) {
  return absl::StrCat("fd=", FdAccess::Get(device));
}

absl::StatusOr<FileDescriptor> ioctl_new_descriptor(const FileDescriptor &fd,
                                                    uint64_t request,
                                                    std::string_view what) {
  ASSIGN_OR_RETURN(int opened, ioctl_named(fd, what, request));
  return FdAccess::Wrap(opened);
}

}  // namespace bedrock::syscalls

namespace bedrock {

ClockReading FileClockNow() {
  struct timespec now{};
  if (::clock_gettime(CLOCK_REALTIME_COARSE, &now) == -1) {
    return ClockReading::Failed(errno);
  }
  return absl::TimeFromTimespec(now);
}

ClockReading FineClockNow() {
  struct timespec now{};
  if (::clock_gettime(CLOCK_REALTIME, &now) == -1) {
    return ClockReading::Failed(errno);
  }
  return absl::TimeFromTimespec(now);
}

struct fuse_backing_map IoctlRequest<FUSE_DEV_IOC_BACKING_OPEN>::Prepare(
    const FileDescriptor &backing) {
  struct fuse_backing_map map = {};
  map.fd = FdAccess::Get(backing);
  return map;
}

}  // namespace bedrock
