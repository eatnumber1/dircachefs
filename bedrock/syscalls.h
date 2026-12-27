// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_SYSCALLS_H_
#define BEDROCK_SYSCALLS_H_

#include <fcntl.h>
#include <linux/perf_event.h>
#include <linux/prctl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <time.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/capability_set.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace bedrock {

// What the request `kRequest` takes: `Argument`, the type of its one argument,
// or void for a request with none; `kName`, the request's name, which a
// refused call names in its status; `Result`, optionally, what the call
// returns when that is not an int (FileDescriptor: the descriptor it opens);
// and, for a request whose argument is not what the kernel reads, a static
// `Prepare` that makes what it reads from the argument (a reference to it, or
// a struct of its own). Specialized in ioctl_requests.h for the requests dcfs
// makes, which a caller includes.
template <uint64_t kRequest>
struct IoctlRequest;

// A request that takes an argument, and one that takes none.
template <uint64_t kRequest>
concept IoctlWithArgument = requires {
  typename IoctlRequest<kRequest>::Argument;
} && !std::is_void_v<typename IoctlRequest<kRequest>::Argument>;
template <uint64_t kRequest>
concept IoctlWithoutArgument = requires {
  typename IoctlRequest<kRequest>::Argument;
} && std::is_void_v<typename IoctlRequest<kRequest>::Argument>;

// What a call of `kRequest` returns: its `Result`, else an int.
template <uint64_t kRequest>
struct IoctlResultType {
  using Type = int;
};
template <uint64_t kRequest>
  requires requires { typename IoctlRequest<kRequest>::Result; }
struct IoctlResultType<kRequest> {
  using Type = IoctlRequest<kRequest>::Result;
};
template <uint64_t kRequest>
using IoctlResult = IoctlResultType<kRequest>::Type;

}  // namespace bedrock

namespace bedrock::syscalls {

absl::Status close(FileDescriptor fd);

// fcntl(fd, F_DUPFD_CLOEXEC, 0).
absl::StatusOr<FileDescriptor> dup(const FileDescriptor &fd);

// --- Per-thread filesystem credentials (see as_caller.h's AsCaller) ---------
//
// setfsuid(2)/setfsgid(2): set the calling thread's filesystem uid/gid.
// The system calls report no error: an id the kernel does not accept is
// silently ignored, and the manpage's only check is to read the value back.
// So each wrapper makes two calls (a failure comes back inside the result,
// decoded here: 1.5): EINVAL for (uid_t)-1, which is the query form and not
// an id; EPERM "did not take" when the id read back differs.
absl::Status setfsuid(uid_t uid);
absl::Status setfsgid(gid_t gid);

// The calling thread's filesystem uid/gid: the manpage idiom, setfsuid(-1)
// changes nothing and returns the current value. Cannot fail.
uid_t fsuid();
gid_t fsgid();

// umask(2): sets the process's file mode creation mask and returns the
// previous one. Cannot fail. Process-wide (the fs_struct is shared by every
// thread not created with CLONE_FS unshared), unlike the credentials above.
mode_t umask(mode_t mask);

// setgroups(2) as the raw system call, which on Linux changes only the
// CALLING THREAD's supplementary groups. Not glibc's setgroups(), which
// broadcasts the change to every thread of the process (the POSIX
// per-process semantics, implemented with a signal to each thread).
absl::Status setgroups(std::span<const gid_t> groups);

// getgroups(2): the calling thread's supplementary groups; with size 0 only
// the count.
absl::StatusOr<int> getgroups(int size, gid_t *list);

// A thread's capability sets.
struct CapabilitySets {
  CapabilitySet effective;
  CapabilitySet permitted;
  CapabilitySet inheritable;
};

// capget(2) and capset(2) of the CALLING THREAD alone (pid 0, version 3).
// capget fails where an LSM refuses it (security_capget,
// kernel/capability.c:123 (Linux v7.3-rc7); SELinux's PROCESS__GETCAP). capset
// fails with EPERM for an effective capability outside the permitted set, or a
// permitted one the thread does not have.
// Pinned: CredentialsFactsTest.ACapsetTakesWhatIsPermittedAndRefusesTheRest
absl::StatusOr<CapabilitySets> capget();
absl::Status capset(const CapabilitySets &sets);

// prctl(2), one option per template argument: PR_CAPBSET_DROP
// (PR_CAPBSET_DROP(2const)) takes capability `arg` out of the calling
// thread's bounding set, so that no program it executes gets it;
// PR_SET_PDEATHSIG (PR_SET_PDEATHSIG(2const)) sets the signal `arg` that the
// calling process is sent when its parent thread ends (0: none).
template <int kOption>
  requires(kOption == PR_CAPBSET_DROP || kOption == PR_SET_PDEATHSIG)
absl::Status prctl(int arg);
template <>
absl::Status prctl<PR_CAPBSET_DROP>(int arg);
template <>
absl::Status prctl<PR_SET_PDEATHSIG>(int arg);

// unshare(2).
absl::Status unshare(int flags);

// setns(2): moves the calling thread into the namespace `fd` refers to.
absl::Status setns(const FileDescriptor &fd, int nstype);

// fchdir(2): makes the directory `fd` (O_PATH allowed) the working
// directory. chroot(2): makes the directory at `path` the root.
absl::Status fchdir(const FileDescriptor &fd);
absl::Status chroot(std::string_view path);

// open_tree(2): the mount at `path` relative to `dirfd` (AT_EMPTY_PATH with an
// empty `path`: `dirfd`'s own), or with OPEN_TREE_CLONE a detached copy of it.
// OPEN_TREE_CLOEXEC is unconditionally added. The daemon reads SOURCE through
// such a copy (CloneSource).
absl::StatusOr<FileDescriptor> open_tree(DirFd dirfd, std::string_view path,
                                         unsigned int flags);

// mount_setattr(2): changes the mount at `path` relative to `dirfd` as `attr`
// says (its whole size is passed as the call's `size`).
absl::Status mount_setattr(DirFd dirfd, std::string_view path,
                           unsigned int flags, const struct mount_attr &attr);

// fspick(2): a filesystem context on the superblock of the mount at `path`
// relative to `dirfd`, for fsconfig's FSCONFIG_CMD_RECONFIGURE.
// FSPICK_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> fspick(DirFd dirfd, std::string_view path,
                                      unsigned int flags);

// fsconfig(2) of a command that takes a key and no value (FSCONFIG_SET_FLAG);
// the keyless form (FSCONFIG_CMD_RECONFIGURE, FSCONFIG_CMD_CREATE) is below,
// with fsopen.
absl::Status fsconfig(const FileDescriptor &fd, unsigned int cmd,
                      std::string_view key);
// The same with a string value (FSCONFIG_SET_STRING).
absl::Status fsconfig(const FileDescriptor &fd, unsigned int cmd,
                      std::string_view key, std::string_view value);

// move_mount(2): moves the mount at `from_path` relative to `from_dirfd` (with
// MOVE_MOUNT_F_EMPTY_PATH and an empty path, `from_dirfd`'s own, such as a
// detached clone) onto `to_path` relative to `to_dirfd`.
absl::Status move_mount(DirFd from_dirfd, std::string_view from_path,
                        DirFd to_dirfd, std::string_view to_path,
                        unsigned int flags);

// fsopen(2): a filesystem context for the filesystem type `fsname`.
// FSOPEN_CLOEXEC is unconditionally added. fsconfig(2) with a command that
// takes no key, value or aux (FSCONFIG_CMD_CREATE makes the context's
// superblock). fsmount(2): a detached mount of the context's superblock,
// with the MOUNT_ATTR_* `attr_flags`; FSMOUNT_CLOEXEC is unconditionally
// added. The daemon mounts fusectl for itself with these (MountFusectl).
absl::StatusOr<FileDescriptor> fsopen(std::string_view fsname,
                                      unsigned int flags);
absl::Status fsconfig(const FileDescriptor &fs_fd, unsigned int cmd);
absl::StatusOr<FileDescriptor> fsmount(const FileDescriptor &fs_fd,
                                       unsigned int flags,
                                       unsigned int attr_flags);

// mkdtemp(3): creates the directory and returns its name; `pattern` ends in
// XXXXXX. mkstemp(3): creates and opens the file, and `pattern` (ending in
// XXXXXX) becomes its name. O_CLOEXEC is added to the file.
absl::StatusOr<std::string> mkdtemp(std::string_view pattern);
absl::StatusOr<FileDescriptor> mkstemp(std::string &pattern);

// sync(2).
void sync();

// nanosleep(2): sleeps for `duration` (EINTR is an error status, as for the
// others), and getpid(2), getppid(2) and gettid(2) (never fail).
absl::Status nanosleep(const struct timespec &duration);
pid_t getpid();
pid_t getppid();
pid_t gettid();

// fcntl(2), one command per template argument as prctl above, the commands
// dcfs uses: F_GETFD (the descriptor's flags, FD_CLOEXEC) and F_GETFL (the
// file status flags) return the flags, and F_SETFL sets the file status
// flags to `argument`; F_SETLEASE takes or gives up a lease (F_RDLCK, F_WRLCK,
// F_UNLCK), and F_SETSIG says which signal tells of its break. A command that
// returns a new descriptor (F_DUPFD) is not one of them: `dup` below is the
// way to one.
template <int kCommand>
  requires(kCommand == F_GETFD || kCommand == F_GETFL)
absl::StatusOr<int> fcntl(const FileDescriptor &fd);
template <int kCommand>
  requires(kCommand == F_SETFL || kCommand == F_SETLEASE ||
           kCommand == F_SETSIG)
absl::Status fcntl(const FileDescriptor &fd, int argument);
template <>
absl::StatusOr<int> fcntl<F_GETFD>(const FileDescriptor &fd);
template <>
absl::StatusOr<int> fcntl<F_GETFL>(const FileDescriptor &fd);
template <>
absl::Status fcntl<F_SETFL>(const FileDescriptor &fd, int argument);
template <>
absl::Status fcntl<F_SETLEASE>(const FileDescriptor &fd, int argument);
template <>
absl::Status fcntl<F_SETSIG>(const FileDescriptor &fd, int argument);

// realpath(3): the canonical absolute path.
absl::StatusOr<std::string> realpath(std::string_view path);

// clock_gettime(2).
absl::StatusOr<struct timespec> clock_gettime(clockid_t clock);

// getrlimit(2), setrlimit(2). flock(2) is syscalls_flock.h's.
absl::StatusOr<struct rlimit> getrlimit(int resource);
absl::Status setrlimit(int resource, const struct rlimit &limit);
// poll(2) of one descriptor: its revents (0 if `timeout_ms` passed).
absl::StatusOr<short> poll(const FileDescriptor &fd, short events,
                           int timeout_ms);

// One descriptor of a poll(2) of several: the events to wait for, and, after
// the call, the ones that happened. An `fd` with no value, or an invalid
// one, is ignored, as poll does a negative number.
struct PollEntry {
  absl::optional_ref<const FileDescriptor> fd;
  int16_t events = 0;
  int16_t revents = 0;
};

// poll(2) of several descriptors: how many have events; each `fds[i].revents`
// says which (0 for all of them if `timeout` passed). `timeout` is not
// negative and at most 2^31-1 ms (about 24 days), or InfiniteDuration() to
// wait for an event.
absl::StatusOr<int> poll(std::span<PollEntry> fds, absl::Duration timeout);

// pidfd_open(2) of `pid` (no flags): a descriptor that polls readable once the
// process has exited.
absl::StatusOr<FileDescriptor> pidfd_open(pid_t pid);

// pidfd_send_signal(2) (no siginfo, no flags): signal `sig` to the process
// `pidfd` refers to, never to another that has since taken its pid. Signal 0
// only checks that the process is there.
absl::Status pidfd_send_signal(const FileDescriptor &pidfd, int sig);

// pidfd_getfd(2) (no flags): a copy, in this process, of descriptor
// `targetfd` of the process `pidfd` refers to (a number in that process's
// table, which is why it is an int). The copy shares the open file
// description, so a flock(2) taken through the original is held as long as
// the copy is open.
absl::StatusOr<FileDescriptor> pidfd_getfd(const FileDescriptor &pidfd,
                                           int targetfd);

// process_vm_readv(2) (no flags) of `local.size()` bytes at `remote` in
// the memory of task `pid` into `local`: how many it read, which is fewer
// where the readable memory there ends. It needs ptrace attach access to
// the task by the real ids (mm/process_vm_access.c:process_vm_rw_core), and
// reads only what the task itself may (no FOLL_FORCE, process_vm_rw_single_vec;
// Linux v6.12 and v7.3-rc7): a PROT_NONE page is EFAULT, as an unmapped one.
// Pinned: ProcessVmReadvFactsTest.AReadThatRunsOffTheReadableMemoryIsShort
// Pinned: ProcessVmReadvFactsTest.NothingReadableThereIsEfault
// Pinned: ProcessVmReadvFactsTest.NoSuchTaskIsEsrch
// Pinned: ProcessVmReadvFactsTest.WithoutCapSysPtraceTheRealUidDecides
absl::StatusOr<size_t> process_vm_readv(pid_t pid, std::span<char> local,
                                        uint64_t remote);

// perf_event_open(2) of thread `tid` on any CPU, in no group, close-on-exec:
// an event of `attr`, whose size this sets. Of another's thread it needs
// CAP_PERFMON or CAP_SYS_ADMIN, whatever kernel.perf_event_paranoid is.
// UNIMPLEMENTED (ENOSYS) without CONFIG_PERF_EVENTS.
absl::StatusOr<FileDescriptor> perf_event_open(struct perf_event_attr attr,
                                               pid_t tid);

// sysconf(_SC_PAGESIZE): the size of a page in bytes, which differs by
// architecture and kernel configuration (4 KiB on x86-64; 4, 16 or 64 KiB on
// arm64), so nothing may assume one.
size_t page_size();

// uname(2): the kernel's names; `release` is what `uname -r` prints.
absl::StatusOr<struct utsname> uname();

// pthread_sigmask(3): changes the blocked signals of the calling thread by
// `set` as `how` says (SIG_BLOCK, SIG_UNBLOCK or SIG_SETMASK).
absl::Status pthread_sigmask(int how, const sigset_t &set);
// The same, returning the mask the change replaced (pthread_sigmask's
// oldset).
absl::StatusOr<sigset_t> pthread_sigmask_old(int how, const sigset_t &set);

// signalfd(2) of a new descriptor that reads the signals of `mask`, which the
// caller has blocked with pthread_sigmask, as signalfd_siginfo structures;
// SFD_CLOEXEC is added. The descriptor polls readable while one is pending.
absl::StatusOr<FileDescriptor> signalfd(const sigset_t &mask);
// read(2) of one signalfd_siginfo from a signalfd: the number of a pending
// signal of its mask, which the read takes; it waits while none is pending
// (the descriptor is blocking).
absl::StatusOr<int> signalfd_read(const FileDescriptor &fd);

// A signal's sa_handler: SIG_DFL, SIG_IGN or a function.
using SignalHandler = void (*)(int);
// sigaction(2): makes `handler` the handler of signal `sig`, with no flags
// of the caller's (so no SA_RESTART: a restartable syscall the handler
// interrupts fails with EINTR, signal(7)) and nothing more blocked while it
// runs.
absl::Status sigaction(int sig, SignalHandler handler);
// sigaction(2) without a new action: the handler of signal `sig` now.
absl::StatusOr<SignalHandler> sigaction_handler(int sig);

// setresuid(2)/setresgid(2) for the whole process, as glibc does. A process
// that has given up root cannot take it back (EPERM).
absl::Status setresuid(uid_t real, uid_t effective, uid_t saved);
absl::Status setresgid(gid_t real, gid_t effective, gid_t saved);
// The same two calls as the kernel has them, which change the credentials of
// the calling thread only: glibc's wrappers above signal every thread of the
// process to change theirs, under a lock of its thread list. For a child of
// fork(2), which has the one thread and must take no lock before its exec
// (RunProgram); not for a process that has more threads and wants all of
// them changed.
absl::Status setresuid_of_this_thread(uid_t real, uid_t effective, uid_t saved);
absl::Status setresgid_of_this_thread(gid_t real, gid_t effective, gid_t saved);

// --- The mount.dcfs wrapper (phase 15): process, mount and socket calls ----

// getuid(2), geteuid(2), getgid(2), getegid(2) (never fail), setsid(2),
// chdir(2) and getcwd(3).
uid_t getuid();
uid_t geteuid();
gid_t getgid();
gid_t getegid();
absl::StatusOr<pid_t> setsid();
absl::Status chdir(std::string_view path);
absl::StatusOr<std::string> getcwd();

// socketpair(2) with SOCK_CLOEXEC added to `type`.
absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> socketpair(
    int domain, int type, int protocol);
// send(2): the bytes transferred. An unconnected peer's EPIPE is a status,
// never SIGPIPE, if `flags` has MSG_NOSIGNAL.
absl::StatusOr<size_t> send(const FileDescriptor &fd, const void *buf,
                            size_t count, int flags);

// What one recvmsg(2) took off a socket: how many bytes of the buffer it
// filled (0 at the end of the stream), and the descriptors (SCM_RIGHTS) that
// arrived with them, which the caller now owns.
struct ReceivedMessage {
  size_t size = 0;
  std::vector<FileDescriptor> fds;
};

// recvmsg(2) into `buffer`, taking at most `max_fds` descriptors with
// MSG_CMSG_CLOEXEC. DataLoss if more descriptors were sent than fit (the
// kernel closes the surplus: man 7 unix).
absl::StatusOr<ReceivedMessage> recvmsg(const FileDescriptor &socket,
                                        std::span<std::byte> buffer,
                                        size_t max_fds);

// sendmsg(2) of `data` with the descriptors `fds` (SCM_RIGHTS), which stay
// the caller's; never SIGPIPE (MSG_NOSIGNAL). The bytes sent.
absl::StatusOr<size_t> sendmsg(const FileDescriptor &socket,
                               std::span<const std::byte> data,
                               std::span<const FileDescriptor *const> fds);

// --- dcfs's own files off the backing filesystem ----------------------------
//
// The daemon's lock file in /run/dcfs (umount_helper.h) and the helper's
// files, by path. Never for a name on the backing filesystem: those are
// backing_syscalls.h's *at calls.

// open(2), O_CLOEXEC added; mkdir(2); unlink(2); stat(2); symlink(2), which
// makes `linkpath` a symbolic link whose target is `target`; readlink(2),
// which returns the whole target of a link made by symlink(2), as dcfs's are
// (such a target is less than PATH_MAX bytes: the kernel copies it with
// getname, which fails with ENAMETOOLONG at PATH_MAX, Linux v7.3-rc7,
// fs/namei.c:172-173 and the symlink syscall at fs/namei.c:5871-5875).
// Pinned: SymlinkFactsTest.ATargetIsShorterThanPathMax
absl::StatusOr<FileDescriptor> open(std::string_view path, int flags,
                                    mode_t mode = 0);
absl::Status mkdir(std::string_view path, mode_t mode);
absl::Status unlink(std::string_view path);
absl::StatusOr<struct stat> stat(std::string_view path);
absl::Status symlink(std::string_view target, std::string_view linkpath);
absl::StatusOr<std::string> readlink(std::string_view path);

// chmod(2), rename(2), rmdir(2) and statfs(2), by path.
absl::Status chmod(std::string_view path, mode_t mode);
absl::Status rename(std::string_view from, std::string_view to);
absl::Status rmdir(std::string_view path);
absl::StatusOr<struct statfs> statfs(std::string_view path);

// mmap(2), munmap(2) and mincore(2): the mapping's address, and for mincore
// one byte per page of [addr, addr + length) in `vec`, whose low bit says the
// page is in the page cache.
absl::StatusOr<void *> mmap(void *addr, size_t length, int prot, int flags,
                            const FileDescriptor &fd, off_t offset);
absl::Status munmap(void *addr, size_t length);
// msync(2): synchronize the mapped range, with MS_SYNC or MS_ASYNC.
absl::Status msync(void *addr, size_t length, int flags);
absl::Status mincore(void *addr, size_t length, unsigned char *vec);
// inotify_init1(2) (IN_CLOEXEC is added to `flags`) and inotify_add_watch(2):
// the watch descriptor.
absl::StatusOr<FileDescriptor> inotify_init1(int flags);
absl::StatusOr<int> inotify_add_watch(const FileDescriptor &fd,
                                      std::string_view path, uint32_t mask);
// inotify_rm_watch(2): watch descriptor `wd` of `fd` goes (an IN_IGNORED
// event is queued for it).
absl::Status inotify_rm_watch(const FileDescriptor &fd, int wd);

// eventfd(2) with EFD_CLOEXEC and EFD_NONBLOCK: a counter that polls
// readable while it is not 0. eventfd_read(3) takes the counter and sets it
// to 0 (EAGAIN while it is 0); eventfd_write(3) adds `value` to it (EINVAL
// for 2^64-1; EAGAIN for a sum above 2^64-2).
absl::StatusOr<FileDescriptor> eventfd(unsigned int initval);
absl::StatusOr<uint64_t> eventfd_read(const FileDescriptor &fd);
absl::Status eventfd_write(const FileDescriptor &fd, uint64_t value);

// --- The thin layer of the backing-reaching calls ---------------------------
//
// One libc call each, typed arguments and a Status: these make
// the syscalls that take a descriptor, file handle or name of the backing
// filesystem, so they are called only by backing_syscalls.h's
// twins (the same names in CamelCase after a Backing prefix:
// BackingFsync). Calling
// one of them anywhere else is refused by the thin_syscall_twin check
// (docs/style.md 1.6b), except at the sites of dcfs's own descriptors that
// tools/thin_syscall_twin_sites.txt lists.

// read(2): the bytes read; 0 at the end. A pipe, a socket and a procfs file
// are dcfs's own descriptors, which is why this one has such sites.
absl::StatusOr<size_t> read(const FileDescriptor &fd, void *buf, size_t count);

// readv(2): the bytes read into `iovcnt` iovecs; 0 at the end.
absl::StatusOr<size_t> readv(const FileDescriptor &fd, const struct iovec *iov,
                             int iovcnt);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> openat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
// openat2(2) of a name that is there already: `resolve` is RESOLVE_* of
// <linux/openat2.h>. O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> openat2(DirFd dirfd, std::string_view pathname,
                                       int flags, uint64_t resolve);

absl::StatusOr<struct statvfs> fstatvfs(const FileDescriptor &fd);
absl::StatusOr<struct stat> fstat(const FileDescriptor &fd);
absl::StatusOr<struct stat> fstatat(DirFd dirfd, std::string_view pathname,
                                    int flags = 0);
absl::Status faccessat(DirFd dirfd, std::string_view pathname, int mode,
                       int flags);

absl::Status name_to_handle_at(DirFd dirfd, std::string_view pathname,
                               file_handle &handle, int &mount_id,
                               int flags = 0);

// O_CLOEXEC is unconditionally added.
absl::StatusOr<FileDescriptor> open_by_handle_at(const FileDescriptor &mount_fd,
                                                 const file_handle &handle,
                                                 int flags = 0);

// Runs `call` on the descriptor's number, for the calls whose arguments are
// not fixed (ioctl below): a result of -1 is the errno status named `what`.
// The one call here that is no man page's: for ioctl alone, and
// raw_fd_access.query reports a call of it elsewhere.
absl::StatusOr<int> call_with_fd(const FileDescriptor &fd,
                                 absl::FunctionRef<int(int)> call,
                                 std::string_view what);

// ioctl(2) of `request`, a refusal of which says it was `what`'s: the typed
// calls below name their request so.
absl::StatusOr<int> ioctl_named(const FileDescriptor &fd, std::string_view what,
                                uint64_t request, auto &&...args) {
  return call_with_fd(
      fd,
      [&](int raw) {
        return ::ioctl(raw, request, std::forward<decltype(args)>(args)...);
      },
      what);
}

// ioctl(2) of a request known only when the program runs, its arguments passed
// on as they are: the one untyped call, for what the kernel forwards (the
// FUSE_IOCTL of dcfs/backing.cc). A request known when the program is built
// has its typed ioctl<kRequest> in ioctl_requests.h.
absl::StatusOr<int> ioctl(const FileDescriptor &fd, unsigned long request,
                          auto &&...args) {
  return ioctl_named(fd, "ioctl", request,
                     std::forward<decltype(args)>(args)...);
}

// ioctl(2) of a request that opens a descriptor (NS_GET_PARENT): the new
// descriptor, owned.
absl::StatusOr<FileDescriptor> ioctl_new_descriptor(const FileDescriptor &fd,
                                                    uint64_t request,
                                                    std::string_view what);

// ioctl(2) of `kRequest` on `fd`, with its argument, or what its `Prepare`
// makes of it.
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> ioctl(
    const FileDescriptor &fd,
    typename IoctlRequest<kRequest>::Argument argument) {
  if constexpr (requires { IoctlRequest<kRequest>::Prepare(argument); }) {
    auto &&prepared = IoctlRequest<kRequest>::Prepare(argument);
    return ioctl_named(fd, IoctlRequest<kRequest>::kName, kRequest, &prepared);
  } else {
    return ioctl_named(fd, IoctlRequest<kRequest>::kName, kRequest, argument);
  }
}

// ioctl(2) of `kRequest` on `fd`, which takes none.
template <uint64_t kRequest>
  requires IoctlWithoutArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> ioctl(const FileDescriptor &fd) {
  if constexpr (std::is_same_v<IoctlResult<kRequest>, FileDescriptor>) {
    return ioctl_new_descriptor(fd, kRequest, IoctlRequest<kRequest>::kName);
  } else {
    return ioctl_named(fd, IoctlRequest<kRequest>::kName, kRequest);
  }
}

// getrandom(2) with no flags: fills `bytes` with random numbers fit for a key.
// The kernel gives up to 256 whole and lets no signal end that, but for one
// early in a boot, while it waits until it has them: EINTR.
inline constexpr size_t kMostRandomBytes = 256;
template <size_t kSize>
  requires(kSize <= kMostRandomBytes)
absl::Status getrandom(std::array<uint8_t, kSize> &bytes) {
  if (::getrandom(bytes.data(), bytes.size(), 0) != -1) return absl::OkStatus();
  return ErrnoToStatus(errno, "getrandom");
}

// The record getdents64(2) writes into the caller's buffer. The kernel
// defines it in include/linux/dirent.h, which is not an exported header (the
// sysroot has no definition), so the layout, which is the syscall's ABI, is
// restated here.
// Pinned: DirentFactsTest.ARecordHasTheInodeNumberAndTheName
struct linux_dirent64 {
  ino64_t d_ino;            // inode number
  off64_t d_off;            // position of the next record, not a byte offset
  unsigned short d_reclen;  // bytes in this record, name included
  unsigned char d_type;     // DT_* file type
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-extensions"
  char d_name[];  // NUL-terminated name
#pragma clang diagnostic pop
};

absl::StatusOr<ssize_t> getdents64(const FileDescriptor &fd, void *dirp,
                                   size_t count);

absl::StatusOr<off_t> lseek(const FileDescriptor &fd, off_t offset, int whence);

absl::StatusOr<struct statx> statx(DirFd dirfd, std::string_view path,
                                   int flags, unsigned int mask);
absl::StatusOr<struct statfs> fstatfs(const FileDescriptor &fd);
// readlinkat(2): one call; returns how many bytes it wrote to `buf`. A
// result equal to `size` may be truncated (backing.cc reports it).
absl::StatusOr<size_t> readlinkat(DirFd dirfd, std::string_view path, char *buf,
                                  size_t size);
// fgetxattr(2)/flistxattr(2): one call each, returning the size. A null
// `value`/`list` with size 0 asks for the size needed. The size-then-read
// loop (the value can grow in between) is backing.cc's.
absl::StatusOr<size_t> fgetxattr(const FileDescriptor &fd,
                                 std::string_view name, void *value,
                                 size_t size);
absl::StatusOr<size_t> flistxattr(const FileDescriptor &fd, char *list,
                                  size_t size);
absl::Status fsetxattr(const FileDescriptor &fd, std::string_view name,
                       std::span<const uint8_t> value, int flags);
absl::Status fremovexattr(const FileDescriptor &fd, std::string_view name);
// The path-following xattr, chmod and utimes calls. backing.cc uses them on
// "/proc/self/fd/<fd>" to reach an O_PATH descriptor's object.
absl::StatusOr<size_t> getxattr(std::string_view path, std::string_view name,
                                void *value, size_t size);
absl::StatusOr<size_t> listxattr(std::string_view path, char *list,
                                 size_t size);
absl::Status setxattr(std::string_view path, std::string_view name,
                      std::span<const uint8_t> value, int flags);
absl::Status removexattr(std::string_view path, std::string_view name);
absl::Status fchmodat(DirFd dirfd, std::string_view path, mode_t mode,
                      int flags);
// fchmodat2(2) (Linux 6.6): fchmodat with flags, by its number, as glibc has it
// from 2.39 on only.
absl::Status fchmodat2(DirFd dirfd, std::string_view path, mode_t mode,
                       int flags);
absl::Status utimensat(DirFd dirfd, std::string_view path,
                       const struct timespec times[2], int flags);

absl::Status linkat(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                    std::string_view newpath, int flags);
absl::Status unlinkat(DirFd dirfd, std::string_view path, int flags);
absl::Status renameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd,
                       std::string_view newpath, unsigned int flags);
absl::Status mkdirat(DirFd dirfd, std::string_view path, mode_t mode);
absl::Status mknodat(DirFd dirfd, std::string_view path, mode_t mode,
                     dev_t dev);
absl::Status symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath);
absl::Status fchmod(const FileDescriptor &fd, mode_t mode);
absl::Status fchownat(DirFd dirfd, std::string_view path, uid_t owner,
                      gid_t group, int flags);
absl::Status futimens(const FileDescriptor &fd, const struct timespec times[2]);
absl::Status ftruncate(const FileDescriptor &fd, off_t length);
// truncate(2): by path, which follows symlinks (an O_PATH descriptor's
// /proc/self/fd/<n> magic link included).
absl::Status truncate(std::string_view path, off_t length);
absl::Status fsync(const FileDescriptor &fd);
absl::Status fdatasync(const FileDescriptor &fd);
// syncfs(2): writes back and flushes the whole filesystem `fd` is on.
absl::Status syncfs(const FileDescriptor &fd);
// sync_file_range(2) of `nbytes` bytes (0: to the end) from `offset` of `fd`'s
// file, with `flags` (SYNC_FILE_RANGE_WAIT_BEFORE | _WRITE | _WAIT_AFTER):
// writes and waits for the pages, and makes no metadata durable and sends no
// flush (man sync_file_range(2); fs/sync.c:ksys_sync_file_range, Linux
// v7.3-rc7).
// Pinned: AppendFactsTest.WithoutTheRootsFsyncTheAppendIsLost
// Read, not pinned: the missing flush, which our disks do not show;
// data_error_fsync_test shows the wait.
absl::Status sync_file_range(const FileDescriptor &fd, int64_t offset,
                             int64_t nbytes, unsigned int flags);
// statmount(2) of the mount whose unique id is `mnt_id` (statx's
// STATX_MNT_ID_UNIQUE), asking for STATMOUNT_SB_BASIC: the superblock flags it
// shows, `sb_flags` (SB_RDONLY, SB_SYNCHRONOUS, SB_DIRSYNC, SB_LAZYTIME, as
// MS_* values; fs/namespace.c:statmount_sb_basic, Linux v6.18). An error if the
// kernel did not fill them.
// Pinned: StatmountLazytimeTest.ShowsLazytimeOfAMountMadeWithItAndNotWithout
absl::StatusOr<uint32_t> statmount_sb_flags(uint64_t mnt_id);
// The same asking for STATMOUNT_MNT_BASIC: the mount's MOUNT_ATTR_* flags,
// `mnt_attr` (MountRuleTest.WhereTheSourceTakesNoAccessTimeDcfsGivesNone sees
// MOUNT_ATTR_IDMAP in it).
absl::StatusOr<uint64_t> statmount_mnt_attr(uint64_t mnt_id);
// The same asking for STATMOUNT_MNT_UIDMAP and STATMOUNT_MNT_GIDMAP: how the
// mount, an idmapped one, maps ids, "uid FIRST SHOWN COUNT,...;gid ...", by the
// caller's user namespace, without the maps this has no ids for. nullopt if the
// kernel does not show it, which it does since Linux 6.15 (fs/namespace.c:
// statmount_mnt_uidmap), or if the mount is not idmapped.
// Pinned: MountIdFactsTest.TheKernelShowsAMountsMapsSince615
absl::StatusOr<std::optional<std::string>> statmount_id_maps(uint64_t mnt_id);
absl::Status fallocate(const FileDescriptor &fd, int mode, off_t offset,
                       off_t len);
absl::StatusOr<size_t> pread(const FileDescriptor &fd, void *buf, size_t count,
                             off_t offset);
// preadv(2): the bytes read into `iovcnt` iovecs at `offset`; 0 at the end.
absl::StatusOr<size_t> preadv(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt, off_t offset);
// copy_file_range(2) of up to `len` bytes from `fd_in` at `off_in` to
// `fd_out` at `off_out` (neither file's offset moves); returns how many
// bytes it copied (0 at the end of `fd_in`).
absl::StatusOr<size_t> copy_file_range(const FileDescriptor &fd_in,
                                       off_t off_in,
                                       const FileDescriptor &fd_out,
                                       off_t off_out, size_t len,
                                       unsigned int flags);
absl::StatusOr<size_t> pwrite(const FileDescriptor &fd, const void *buf,
                              size_t count, off_t offset);
// pwritev(2): the bytes written from `iovcnt` iovecs at `offset`.
absl::StatusOr<size_t> pwritev(const FileDescriptor &fd,
                               const struct iovec *iov, int iovcnt,
                               off_t offset);
// pwritev2(2) with the per-call RWF_* `flags`.
absl::StatusOr<size_t> pwritev2(const FileDescriptor &fd,
                                std::span<const struct iovec> iov, off_t offset,
                                int flags);
absl::StatusOr<size_t> write(const FileDescriptor &fd, const void *buf,
                             size_t count);

// writev(2): the bytes written from `iovcnt` iovecs.
absl::StatusOr<size_t> writev(const FileDescriptor &fd, const struct iovec *iov,
                              int iovcnt);

// mount(2) and umount2(2). Null `source`, `fstype` and `data` are allowed.
absl::Status mount(const char *source, std::string_view target,
                   const char *fstype, unsigned long flags, const void *data);
absl::Status umount2(std::string_view target, int flags);

// quotactl(2): `cmd` is QCMD(subcmd, type), `special` a block special file
// (none: commands that need no superblock), which names a superblock by its
// device number, anonymous (FUSE's) included (fs/quota/quota.c:quotactl_block,
// fs/super.c:user_get_super). It waits for a teardown of that superblock in
// progress (s_umount), then ENODEV. On Linux 6.12 and 6.18 a stale dying one
// listed ahead of a live one with the number is ENODEV too, so that means gone
// only after ENOSYS (alive, no quota operations) from the same file.
// Pinned: FusectlFactsTest.TheProbeWaitsForAPlainUnmountsTeardown
// Read, not pinned: the stale one, which no test can put ahead.
absl::Status quotactl(int cmd, std::optional<std::string_view> special, int id,
                      void *addr);

// The `fd=N` option of a FUSE mount's data, N the number of `device`, an
// open /dev/fuse (Linux fs/fuse/inode.c, fuse_parse_param): the kernel
// takes the number, not a descriptor, so it leaves the syscall layer here
// as text, as ProcFdPath's does.
// Pinned: FuseInitFactsTest.TheKernelsOfferIsTheRecordedOne
std::string FuseDeviceOption(const FileDescriptor &device);

}  // namespace bedrock::syscalls

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
namespace syscalls {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock::syscalls;
}  // namespace syscalls
}  // namespace dcfs

#endif  // BEDROCK_SYSCALLS_H_
