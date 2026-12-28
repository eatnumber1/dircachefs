// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the functions of dcfs/backing.cc that read
// a symlink, an object's attributes or the filesystem's size, or sync a
// directory (harness_read_calls.cc): the opens and the calls. Each stub checks
// what it is asked for, and answers as its call may: any errno, or what the
// ghost has (read_calls_ghost.h).
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/statvfs.h>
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
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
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

absl::StatusOr<FileDescriptor> OpenNode(Context &, InodeId id, int flags) {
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

absl::StatusOr<FileDescriptor> FileHandle::OpenOn(const FileDescriptor &mount,
                                                  int flags) const {
  Check(Is(mount, ReadFd::kQuietMount), "moves-the-access-time");
  Check(handle_type == kReadHandleType, "another-object");
  Check(flags == (O_PATH | O_NOFOLLOW), "another-open");
  absl::Status opened = Calls("open-by-handle");
  if (!opened.ok()) return opened;
  return Descriptor(ReadFd::kQuiet);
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

// Of the root: "." on a mount.
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view path,
                                             int flags, mode_t) {
  dcfs::Check(dcfs::Is(*dir.descriptor(), dcfs::ReadFd::kQuietMount),
              "moves-the-access-time");
  dcfs::Check(path == ".", "another-object");
  dcfs::Check(flags == (O_PATH | O_NOFOLLOW), "another-open");
  absl::Status opened = dcfs::Calls("open");
  if (!opened.ok()) return opened;
  return dcfs::Descriptor(dcfs::ReadFd::kQuiet);
}

absl::StatusOr<struct statx> BackingStatx(DirFd fd, std::string_view path,
                                          int flags, unsigned int mask) {
  dcfs::Check(dcfs::IsTheObject(*fd.descriptor()), "another-descriptor");
  dcfs::Check(path.empty() && flags == AT_EMPTY_PATH, "statx-of-a-path");
  dcfs::Check((mask & STATX_SIZE) != 0, "size-not-asked-for");
  constexpr unsigned int kStored = STATX_BASIC_STATS | STATX_BTIME;
  dcfs::Check(!dcfs::g_calls.every_attribute || (mask & kStored) == kStored,
              "attributes-not-asked-for");
  absl::Status read = dcfs::Calls("statx");
  if (!read.ok()) return read;
  return dcfs::Statx();
}

// As much of the target as has room (readlinkat(2)). A read through the
// descriptor that is given is a program's own; one by a nodeid is dcfs's, and
// may move no access time. (BackingReadlinkat, whose room is a char * by the
// shape of its syscall.)
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name, as the
// symbol it overrides (`__asm__`).
absl::StatusOr<size_t>
ReadTarget(DirFd fd, std::string_view path, signed char *absl_nonnull buf, size_t size) __asm__(
    "_ZN7bedrock17BackingReadlinkatENS_5DirFdENSt3__117basic_string_viewIcNS1_1"
    "1char_traitsIcEEEEPcm");
absl::StatusOr<size_t> ReadTarget(DirFd fd, std::string_view path,
                                  signed char *absl_nonnull buf, size_t size) {
  dcfs::Check(dcfs::IsTheObject(*fd.descriptor()), "another-descriptor");
  dcfs::Check(path.empty(), "readlink-of-a-path");
  absl::Status read = dcfs::Calls("readlink");
  if (!read.ok()) return read;
  size_t length = std::min(size, dcfs::g_calls.target.length);
  std::span<signed char> to = SpanOf(buf, size);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) {
    to[i] = static_cast<signed char>(dcfs::g_calls.target.bytes[i]);
  }
  return length;
}
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<struct statvfs> BackingFstatvfs(const FileDescriptor &fd) {
  dcfs::Check(dcfs::Is(fd, dcfs::ReadFd::kMount), "another-descriptor");
  absl::Status read = dcfs::Calls("statvfs");
  if (!read.ok()) return read;
  struct statvfs size = {};
  size.f_blocks = dcfs::g_calls.blocks;
  return size;
}

}  // namespace bedrock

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
