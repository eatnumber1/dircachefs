// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The link-time fakes of backing_syscalls_hooks_test.cc, declared with the
// symbol the linker resolves (-Wl,--wrap of the mangled name), so that each
// has external linkage by its declaration.
#ifndef DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_
#define DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_

#include <sys/types.h>

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_fd.h"
#include "dcfs/fd.h"

namespace dcfs {

absl::StatusOr<size_t>
WrapRead(const FileDescriptor &fd, void *buf, size_t count) asm(
    "__wrap__ZN4dcfs8syscalls4readERKNS_14FileDescriptorEPvm");
absl::StatusOr<size_t> WrapBackingRead(
    const BackingFd &fd, void *buf,
    size_t count) asm("__wrap__ZN4dcfs8syscalls4readERKNS_9BackingFdEPvm");
absl::StatusOr<FileDescriptor>
WrapOpenat(DirFd dirfd, std::string_view path, int flags, mode_t mode) asm(
    "__wrap__ZN4dcfs8syscalls6openatENS_5DirFdENSt3__117basic_string_viewIcNS2_"
    "11char_traitsIcEEEEij");
absl::Status
WrapRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__wrap__ZN4dcfs8syscalls9renameat2ENS_5DirFdENSt3__117basic_string_viewIcN"
    "S2_11char_traitsIcEEEES1_S6_j");
absl::StatusOr<size_t>
WrapCopyFileRange(const FileDescriptor &fd_in, off_t off_in, const FileDescriptor &fd_out, off_t off_out, size_t len, unsigned int flags) asm(
    "__wrap__ZN4dcfs8syscalls15copy_file_rangeERKNS_14FileDescriptorElS3_lmj");

absl::Status WrapFsync(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs8syscalls5fsyncERKNS_14FileDescriptorE");
absl::Status WrapFdatasync(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs8syscalls9fdatasyncERKNS_14FileDescriptorE");
absl::Status WrapSyncfs(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs8syscalls6syncfsERKNS_14FileDescriptorE");

}  // namespace dcfs

#endif  // DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_
