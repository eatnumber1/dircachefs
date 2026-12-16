// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The wrappers of the system calls that only tests and test programs make
// (russ, 2026-12-14: a non-production wrapper belongs in a testonly library,
// not in dcfs/syscalls.h): the production daemon never calls them. Each turns
// a failed call into the errno Status the way dcfs::syscalls does. The one
// raw call of each lives in syscalls_extra.cc, which //tools:raw_syscalls_test
// leaves out as it does the wrappers of dcfs/syscalls.cc.
#ifndef DCFS_TESTONLY_SYSCALLS_EXTRA_H_
#define DCFS_TESTONLY_SYSCALLS_EXTRA_H_

#include <cstdint>
#include <string_view>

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

// cachestat(2): how many pages of `range` of `fd`'s file are in the page
// cache, dirty, under writeback and evicted (struct cachestat,
// <linux/mman.h>). No libc wrapper exists; `flags` must be 0. Documented
// at mm/filemap.c:SYSCALL_DEFINE4(cachestat) (Linux v7.3-rc7).
absl::Status Cachestat(const FileDescriptor &fd,
                       const struct cachestat_range &range,
                       struct cachestat &cstat, unsigned int flags);

// io_setup(2): a new asynchronous I/O context for up to `events` requests,
// as the kernel's handle (no libc wrapper), and io_destroy(2) of one.
// Linux 6.18 fs/aio.c:SYSCALL_DEFINE2(io_setup).
absl::StatusOr<uint64_t> IoSetup(unsigned events);
absl::Status IoDestroy(uint64_t context);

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

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SYSCALLS_EXTRA_H_
