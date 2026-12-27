// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The link-time fakes of backing_syscalls_hooks_test.cc, declared with the
// symbol the linker resolves (-Wl,--wrap of the mangled name), so that each
// has external linkage by its declaration.
#ifndef DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_
#define DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_fd.h"
#include "bedrock/fd.h"

namespace dcfs {

absl::StatusOr<size_t>
WrapRead(const FileDescriptor &fd, void *buf, size_t count) asm(
    "__wrap__ZN7bedrock8syscalls4readERKNS_14FileDescriptorEPvm");
absl::StatusOr<size_t> WrapBackingRead(
    const BackingFd &fd, void *buf,
    size_t count) asm("__wrap__ZN7bedrock8syscalls4readERKNS_9BackingFdEPvm");
absl::StatusOr<FileDescriptor>
WrapOpenat(DirFd dirfd, std::string_view path, int flags, mode_t mode) asm(
    "__wrap__ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_string_viewIcN"
    "S2_11char_traitsIcEEEEij");
absl::Status
WrapRenameat2(DirFd olddirfd, std::string_view oldpath, DirFd newdirfd, std::string_view newpath, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls9renameat2ENS_5DirFdENSt3__117basic_string_view"
    "IcNS2_11char_traitsIcEEEES1_S6_j");
absl::StatusOr<size_t>
WrapCopyFileRange(const FileDescriptor &fd_in, off_t off_in, const FileDescriptor &fd_out, off_t off_out, size_t len, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls15copy_file_rangeERKNS_14FileDescriptorElS3_"
    "lmj");

absl::Status WrapFsync(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock8syscalls5fsyncERKNS_14FileDescriptorE");
absl::Status WrapFdatasync(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock8syscalls9fdatasyncERKNS_14FileDescriptorE");
absl::Status WrapSyncfs(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock8syscalls6syncfsERKNS_14FileDescriptorE");

// The calls of backing_syscalls.h that have no Backing* twin.
absl::StatusOr<BackingFd>
WrapOpenTree(const BackingFd &dirfd, std::string_view path, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls9open_treeERKNS_9BackingFdENSt3__117basic_stri"
    "ng_viewIcNS4_11char_traitsIcEEEEj");

absl::StatusOr<int>
WrapInotifyAddWatch(const FileDescriptor &inotify, const BackingFd &target, uint32_t mask) asm(
    "__wrap__ZN7bedrock8syscalls17inotify_add_watchERKNS_14FileDescriptorERKNS"
    "_9BackingFdEj");

absl::StatusOr<size_t>
WrapGetxattr(const BackingFd &fd, std::string_view name, void *value, size_t size) asm(
    "__wrap__ZN7bedrock8syscalls8getxattrERKNS_9BackingFdENSt3__117basic_strin"
    "g_viewIcNS4_11char_traitsIcEEEEPvm");

absl::StatusOr<size_t>
WrapListxattr(const BackingFd &fd, void *list, size_t size) asm(
    "__wrap__ZN7bedrock8syscalls9listxattrERKNS_9BackingFdEPvm");

absl::Status
WrapSetxattr(const BackingFd &fd, std::string_view name, std::span<const uint8_t> value, int flags) asm(
    "__wrap__ZN7bedrock8syscalls8setxattrERKNS_9BackingFdENSt3__117basic_strin"
    "g_viewIcNS4_11char_traitsIcEEEENS4_4spanIKhLm18446744073709551615EEEi");

absl::Status WrapRemovexattr(const BackingFd &fd, std::string_view name) asm(
    "__wrap__ZN7bedrock8syscalls11removexattrERKNS_9BackingFdENSt3__117basic_s"
    "tring_viewIcNS4_11char_traitsIcEEEE");

absl::Status WrapTruncate(const BackingFd &fd, off_t length) asm(
    "__wrap__ZN7bedrock8syscalls8truncateERKNS_9BackingFdEl");

absl::StatusOr<BackingFd> WrapOpen(
    const BackingFd &fd, int flags,
    mode_t mode) asm("__wrap__ZN7bedrock8syscalls4openERKNS_9BackingFdEij");

absl::Status WrapFchmodat(const BackingFd &fd, mode_t mode) asm(
    "__wrap__ZN7bedrock8syscalls8fchmodatERKNS_9BackingFdEj");

absl::Status
WrapUtimensat(const BackingFd &fd, const struct timespec times[2]) asm(
    "__wrap__ZN7bedrock8syscalls9utimensatERKNS_9BackingFdEPK8timespec");

absl::StatusOr<std::string>
WrapReadlink(const FileDescriptor &fd_dir, const BackingFd &fd) asm(
    "__wrap__ZN7bedrock8syscalls8readlinkERKNS_14FileDescriptorERKNS_"
    "9BackingFdE");

absl::StatusOr<int>
WrapFuseBackingOpen(const FileDescriptor &device, const BackingFd &backing) asm(
    "__wrap__ZN7bedrock8syscalls5ioctlILm1074849025EQaa17IoctlWithArgumentIXT_"
    "EEsr3stdE9is_same_vINS_12IoctlRequestIXT_EE8ArgumentERKNS_14FileDescripto"
    "rEEEEN4absl12lts_202608178StatusOrINS_15IoctlResultTypeIXT_EE4TypeEEES7_R"
    "KNS_9BackingFdE");

}  // namespace dcfs

#endif  // DCFS_BACKING_SYSCALLS_HOOKS_TEST_FAKES_H_
