// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The wrappers of the system calls that only tests and test programs make
// (russ, 2026-12-14: a non-production wrapper belongs in a testonly library,
// not in dcfs/syscalls.h): the production daemon never calls them. Each turns
// a failed call into the errno Status the way dcfs::syscalls does. The one
// raw call of each lives in syscalls_extra.cc, which the raw_syscall matcher
// (tools/style_matchers) leaves out as it does the wrappers of
// dcfs/syscalls.cc.
#ifndef DCFS_TESTONLY_SYSCALLS_EXTRA_H_
#define DCFS_TESTONLY_SYSCALLS_EXTRA_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

// cachestat's types, from <linux/mman.h>, which syscalls_extra.cc includes
// (not here, for the reason dcfs/syscalls.h gives).
// NOLINTNEXTLINE(readability-identifier-naming): the kernel's name.
struct cachestat_range;
// NOLINTNEXTLINE(readability-identifier-naming): the kernel's name.
struct cachestat;

namespace dcfs {

// access(2): whether the calling process may reach `path` as `mode` (R_OK,
// W_OK, X_OK or F_OK) says; the error is why not.
absl::Status Access(std::string_view path, int mode);

// The persona that makes personality(2) only read the current one (man
// personality(2); Linux 6.18 kernel/exec_domain.c).
inline constexpr uint64_t kPersonalityQuery = 0xffffffff;

// personality(2): sets the calling process's execution domain and flags to
// `persona`, or only reads them for kPersonalityQuery, and returns the one
// that was in force. The children it executes keep it (ADDR_NO_RANDOMIZE for
// a run whose addresses must not vary).
absl::StatusOr<uint64_t> Personality(uint64_t persona);

// cachestat(2): how many pages of `range` of `fd`'s file are in the page
// cache, dirty, under writeback and evicted (struct cachestat,
// <linux/mman.h>). No libc wrapper exists; `flags` must be 0. Documented
// at mm/filemap.c:SYSCALL_DEFINE4(cachestat) (Linux v7.3-rc7).
absl::Status Cachestat(const FileDescriptor &fd,
                       const struct cachestat_range &range,
                       struct cachestat &cstat, unsigned int flags);

// sync_file_range(2) of `nbytes` bytes (0: to the end) from `offset` of `fd`'s
// file, with `flags` (SYNC_FILE_RANGE_WAIT_BEFORE | _WRITE | _WAIT_AFTER):
// writes and waits for the pages, and makes no metadata durable and sends no
// flush (man sync_file_range(2); fs/sync.c:ksys_sync_file_range, Linux
// v7.3-rc7).
absl::Status SyncFileRange(const FileDescriptor &fd, int64_t offset,
                           int64_t nbytes, unsigned int flags);

// SyncFileRange of the whole file with WAIT_BEFORE | WRITE | WAIT_AFTER.
absl::Status SyncFileRangeAll(const FileDescriptor &fd);

// statmount(2) of the mount whose unique id is `mnt_id` (statx's
// STATX_MNT_ID_UNIQUE), asking for STATMOUNT_SB_BASIC: the superblock flags it
// shows, `sb_flags` (SB_RDONLY, SB_SYNCHRONOUS, SB_DIRSYNC, SB_LAZYTIME, as
// MS_* values; fs/namespace.c:statmount_sb_basic, Linux v6.18). An error if the
// kernel did not fill them.
absl::StatusOr<uint32_t> StatmountSuperblockFlags(uint64_t mnt_id);

// madvise(2) of MADV_DONTFORK: a child forked from now on has nothing mapped
// at the `length` bytes from `address` (page aligned).
absl::Status MadviseDontFork(void *address, size_t length);

// io_setup(2): a new asynchronous I/O context for up to `events` requests,
// as the kernel's handle (no libc wrapper), and io_destroy(2) of one.
// Linux 6.18 fs/aio.c:SYSCALL_DEFINE2(io_setup).
absl::StatusOr<uint64_t> IoSetup(unsigned events);
absl::Status IoDestroy(uint64_t context);

// One finished asynchronous request: the `tag` it was submitted with, and
// its result (the bytes transferred, or a negative errno).
struct IoEvent {
  uint64_t tag = 0;
  int64_t result = 0;
};

// io_submit(2) of one IOCB_CMD_PREAD of `buffer.size()` bytes from `offset`
// of `fd`, which stays open until the request finishes, into `buffer`, which
// the kernel fills in. `tag` comes back in its IoEvent. Linux 6.18
// fs/aio.c:SYSCALL_DEFINE3(io_submit).
absl::Status IoSubmitRead(uint64_t context, const FileDescriptor &fd,
                          std::span<std::byte> buffer, uint64_t offset,
                          uint64_t tag);

// The same with IOCB_CMD_PWRITE of `data` at `offset`; `data` stays valid
// until the request finishes.
absl::Status IoSubmitWrite(uint64_t context, const FileDescriptor &fd,
                           std::span<const std::byte> data, uint64_t offset,
                           uint64_t tag);

// io_getevents(2) with no timeout: blocks until at least `min_events` of the
// context's requests have finished, then returns up to `max_events` of them,
// in the order they finished. Linux 6.18 fs/aio.c:SYSCALL_DEFINE5.
absl::StatusOr<std::vector<IoEvent>> IoGetevents(uint64_t context,
                                                 unsigned min_events,
                                                 unsigned max_events);

// rseq(2) of `area` (struct rseq, <linux/rseq.h>) of `length` bytes with
// `flags` (RSEQ_FLAG_UNREGISTER) and `signature`; no libc wrapper. A kernel
// built without CONFIG_RSEQ answers UNIMPLEMENTED (ENOSYS).
absl::Status Rseq(void *area, uint32_t length, int flags, uint32_t signature);

// bpf(2) of `command` (<linux/bpf.h>) with the `size` bytes of `attr`; no
// libc wrapper. A kernel built without CONFIG_BPF_SYSCALL answers
// UNIMPLEMENTED (ENOSYS). A result that is a descriptor (BPF_MAP_CREATE and
// the like succeeding) is returned as a number the caller must close.
absl::StatusOr<int> Bpf(int command, void *attr, unsigned size);

// reboot(2) of `command` (LINUX_REBOOT_CMD_*, <linux/reboot.h>; glibc's
// RB_AUTOBOOT is the restart), which ends the machine the way the command
// says. It returns only for a command it refuses: the error is why.
absl::Status Reboot(int command);

// klogctl(3) (syslog(2)) of `type` (SYSLOG_ACTION_*, <linux/syslog.h>) into
// `buffer`: the bytes read, or for a type that reads nothing its answer
// (SYSLOG_ACTION_SIZE_BUFFER: the ring buffer's size).
absl::StatusOr<int> Klogctl(int type, std::span<char> buffer);

// epoll_create1(2) with EPOLL_CLOEXEC: a new epoll instance.
absl::StatusOr<FileDescriptor> EpollCreate1();

// epoll_ctl(2) of EPOLL_CTL_ADD: `epoll` watches `fd` for input (EPOLLIN).
// The add polls `fd` once, holding the instance's mutex while it does
// (fs/eventpoll.c:do_epoll_ctl, ep_insert; Linux v7.3).
absl::Status EpollCtlAddForInput(const FileDescriptor &epoll,
                                 const FileDescriptor &fd);

// memfd_create(2): an anonymous file named `name` (only a label) with
// MFD_CLOEXEC added to `flags`.
absl::StatusOr<FileDescriptor> MemfdCreate(std::string_view name,
                                           unsigned int flags);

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
absl::StatusOr<ReceivedMessage> Recvmsg(const FileDescriptor &socket,
                                        std::span<std::byte> buffer,
                                        size_t max_fds);

// sendmsg(2) of `data` with the descriptors `fds` (SCM_RIGHTS), which stay
// the caller's; never SIGPIPE (MSG_NOSIGNAL). The bytes sent.
absl::StatusOr<size_t> Sendmsg(const FileDescriptor &socket,
                               std::span<const std::byte> data,
                               std::span<const FileDescriptor *const> fds);

// shutdown(2) of `how` (SHUT_RD, SHUT_WR or SHUT_RDWR) on a connected
// socket: every descriptor of the connection, the peer's included, sees the
// end of the stream, whoever else still holds it open.
absl::Status Shutdown(const FileDescriptor &socket, int how);

// listen(2) on a bound stream socket: up to `backlog` connections wait for
// accept4(2), whenever it comes (unix(7)).
absl::Status Listen(const FileDescriptor &socket, int backlog);

// accept4(2) of the next connection on `listener`, blocking while there is
// none, with SOCK_CLOEXEC added to `flags`.
absl::StatusOr<FileDescriptor> Accept4(const FileDescriptor &listener,
                                       int flags);

// A stream socket of AF_UNIX bound to `path` and listening (socket, bind and
// listen): the socket file exists once this returns, so a peer that connects
// afterwards is queued, not refused. InvalidArgument for a `path` of 108
// bytes or more (sockaddr_un's sun_path); bind(2)'s errno otherwise, as
// EADDRINUSE for a path that is there. The caller removes the file.
absl::StatusOr<FileDescriptor> ListenUnix(std::string_view path, int backlog);

// A stream socket of AF_UNIX connected to the one at `path`: InvalidArgument
// for a `path` that does not fit, else connect(2)'s errno.
absl::StatusOr<FileDescriptor> ConnectUnix(std::string_view path);

// A datagram socket of AF_UNIX bound to `path` (socket and bind): a peer that
// sends to the path reaches it. InvalidArgument for a `path` of 108 bytes or
// more; bind(2)'s errno otherwise. The caller removes the file.
absl::StatusOr<FileDescriptor> BindUnixDatagram(std::string_view path);

// A datagram socket of AF_UNIX connected to the one at `path`, with an address
// of its own (autobound: unix(7)), so that the peer can answer it: send(2)
// goes to the peer. InvalidArgument for a `path` that does not fit, else
// bind(2)'s or connect(2)'s errno.
absl::StatusOr<FileDescriptor> ConnectUnixDatagram(std::string_view path);

// madvise(2) of `advice` on [`addr`, `addr` + `length`), mprotect(2) of it
// to `prot`, and mremap(2) of it to `new_length` with MREMAP_MAYMOVE, which
// returns where it is now: what a mapping of a file can be put through
// (kernel_facts_mapping_test).
absl::Status Madvise(void *addr, size_t length, int advice);
absl::Status Mprotect(void *addr, size_t length, int prot);
absl::StatusOr<void *> Mremap(void *addr, size_t length, size_t new_length);
// remap_file_pages(2) of [`addr`, `addr` + `length`), a shared mapping, to
// the file's page `pgoff`: since Linux 4.0 a new mapping of the vma's file
// (mm/mmap.c, do_mmap), which runs that file's ->mmap.
absl::Status RemapFilePages(void *addr, size_t length, size_t pgoff);

// Takes ownership of descriptor number `fd`, which this process inherited
// from its parent (a socket the parent made and left on standard input):
// EBADF when it is not open. The caller must not own it already.
absl::StatusOr<FileDescriptor> AdoptInheritedDescriptor(int fd);

// The numbers of `fds`, which keep their owners: for an interface that
// passes descriptors as ints (the vhost-user device's messages). Valid while
// the descriptors are open.
std::vector<int> DescriptorNumbers(std::span<const FileDescriptor> fds);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SYSCALLS_EXTRA_H_
