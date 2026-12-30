// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the functions of dcfs/backing.cc that read
// a symlink, an object's attributes or the filesystem's size, or sync a
// directory (harness_read_calls.cc): the opens and the calls. Each stub checks
// what it is asked for, and answers as its call may: any errno, or what the
// ghost has (read_calls_ghost.h). The calls that a coroutine waits for are
// ringwork's, which are none of bedrock's here: one that is made without a wait
// has no stub.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/read_calls_ghost.h"

namespace dcfs {

ReadCallsGhost g_calls;

namespace {

// A descriptor is its number alone (bedrock/fd.h).
FileDescriptor Descriptor(ReadFd which) {
  FileDescriptor fd;
  static_assert(sizeof(fd) == sizeof(which));
  *reinterpret_cast<int *>(&fd) = static_cast<int>(which);
  return fd;
}
bool Is(const FileDescriptor &fd, ReadFd which) {
  return *reinterpret_cast<const int *>(&fd) == static_cast<int>(which);
}

// An object is read through the descriptor that is given, or through one that
// moves no access time.
bool IsTheObject(const FileDescriptor &fd) {
  return Is(fd, g_calls.by_nodeid ? ReadFd::kQuiet : ReadFd::kGiven);
}

// A call that is made now: whether it fails.
absl::Status Calls(const void *absl_nonnull name) {
  Check(g_calls.error == 0, "called-after-a-failure");
  ++g_calls.calls;
  if (!Either(name)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_calls.error = StatusToErrno(failed);
  return failed;
}

// The same of a call that a coroutine waits for, while another is served.
absl::Status Waits(const void *absl_nonnull name) {
  g_calls.request->unique = Any64("unique-of-another");
  g_calls.request->backing_calls = Any64("calls-of-another");
  return Calls(name);
}

absl::StatusOr<struct statx> Statx() {
  struct statx stx = {};
  stx.stx_size = g_calls.size;
  return stx;
}

absl::Status Syncs(const FileDescriptor &fd, bool datasync) {
  Check(Is(fd, ReadFd::kOpened), "another-descriptor");
  Check(datasync == g_calls.datasync, "another-sync");
  return Calls("sync");
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenNode(Context &, Request &, InodeId id,
                                        int flags) {
  Check(id == kReadInode, "another-object");
  Check(flags == (O_RDONLY | O_DIRECTORY), "another-open");
  absl::Status opened = Calls("open");
  if (!opened.ok()) return opened;
  return Descriptor(ReadFd::kOpened);
}

absl::StatusOr<FileDescriptor> ReopenFd(const FileDescriptor &fd, int flags) {
  Check(Is(fd, ReadFd::kGiven), "another-descriptor");
  Check(flags == (O_RDONLY | O_DIRECTORY | O_CLOEXEC), "another-open");
  absl::Status opened = Calls("reopen");
  if (!opened.ok()) return opened;
  return Descriptor(ReadFd::kOpened);
}

namespace {

// One of the source's mounts, whose number is `kWhich`, if it was set.
template <ReadFd kWhich>
absl::StatusOr<const FileDescriptor *absl_nonnull> Mount() {
  static constexpr int kNumber = static_cast<int>(kWhich);
  absl::Status got = Calls("mount");
  if (!got.ok()) return got;
  return reinterpret_cast<const FileDescriptor *>(&kNumber);
}

}  // namespace

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get() const {
  return Mount<ReadFd::kMount>();
}
absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::GetNoAtime()
    const {
  return Mount<ReadFd::kQuietMount>();
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs

namespace bedrock {

absl::Status BackingFsync(const FileDescriptor &fd) {
  return dcfs::Syncs(fd, /*datasync=*/false);
}
absl::Status BackingFdatasync(const FileDescriptor &fd) {
  return dcfs::Syncs(fd, /*datasync=*/true);
}

}  // namespace bedrock

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.

co::Co<absl::StatusOr<FileDescriptor>>
OpenedByHandle(const FileDescriptor &mount_fd, const file_handle &handle, int flags) __asm__(
    "_ZN2co8syscalls17open_by_handle_atERKN7bedrock14FileDescriptorERK11file_"
    "handlei");
co::Co<absl::StatusOr<FileDescriptor>> OpenedByHandle(
    const FileDescriptor &mount_fd, const file_handle &handle, int flags) {
  Check(Is(mount_fd, ReadFd::kQuietMount), "moves-the-access-time");
  Check(handle.handle_type == kReadHandleType, "another-object");
  Check(flags == (O_PATH | O_NOFOLLOW), "another-open");
  absl::Status opened = Waits("open-by-handle");
  if (!opened.ok()) co_return opened;
  co_return Descriptor(ReadFd::kQuiet);
}

// Of the root: "." on a mount.
co::Co<absl::StatusOr<FileDescriptor>>
OpenedAt(DirFd dirfd, std::string_view path, int flags) __asm__(
    "_ZN2co8syscalls6openatEN7bedrock5DirFdENSt3__117basic_string_viewIcNS3_"
    "11char_traitsIcEEEEi");
co::Co<absl::StatusOr<FileDescriptor>> OpenedAt(DirFd dirfd,
                                                std::string_view path,
                                                int flags) {
  Check(Is(*dirfd.descriptor(), ReadFd::kQuietMount), "moves-the-access-time");
  Check(path == ".", "another-object");
  Check(flags == (O_PATH | O_NOFOLLOW), "another-open");
  absl::Status opened = Waits("open");
  if (!opened.ok()) co_return opened;
  co_return Descriptor(ReadFd::kQuiet);
}

co::Co<absl::StatusOr<struct statx>>
StatOfIt(DirFd dirfd, std::string_view path, int flags, unsigned int mask) __asm__(
    "_ZN2co8syscalls5statxEN7bedrock5DirFdENSt3__117basic_string_viewIcNS3_"
    "11char_traitsIcEEEEij");
co::Co<absl::StatusOr<struct statx>> StatOfIt(DirFd dirfd,
                                              std::string_view path, int flags,
                                              unsigned int mask) {
  Check(IsTheObject(*dirfd.descriptor()), "another-descriptor");
  Check(path.empty() && flags == AT_EMPTY_PATH, "statx-of-a-path");
  Check((mask & STATX_SIZE) != 0, "size-not-asked-for");
  constexpr unsigned int kStored = STATX_BASIC_STATS | STATX_BTIME;
  Check(!g_calls.every_attribute || (mask & kStored) == kStored,
        "attributes-not-asked-for");
  absl::Status read = Waits("statx");
  if (!read.ok()) co_return read;
  co_return Statx();
}

// As much of the target as has room (readlinkat(2)). A read through the
// descriptor that is given is a program's own; one by a nodeid is dcfs's, and
// may move no access time.
co::Co<absl::StatusOr<size_t>>
TargetOfIt(DirFd dirfd, std::string_view path, void *absl_nonnull buf, size_t size) __asm__(
    "_ZN2co8syscalls10readlinkatEN7bedrock5DirFdENSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEEPvm");
co::Co<absl::StatusOr<size_t>> TargetOfIt(DirFd dirfd, std::string_view path,
                                          void *absl_nonnull buf, size_t size) {
  Check(IsTheObject(*dirfd.descriptor()), "another-descriptor");
  Check(path.empty(), "readlink-of-a-path");
  absl::Status read = Waits("readlink");
  if (!read.ok()) co_return read;
  size_t length = std::min(size, g_calls.target.length);
  std::span<signed char> to = SpanOf(static_cast<signed char *>(buf), size);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) {
    to[i] = static_cast<signed char>(g_calls.target.bytes[i]);
  }
  co_return length;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name. (`int`:
// what a FileDescriptor is.) A close that fails is told nobody.
absl::Status CloseFd(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseFd(int &fd) {
  Check(fd == static_cast<int>(ReadFd::kOpened) ||
            fd == static_cast<int>(ReadFd::kQuiet),
        "closed-another");
  fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
