// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The system calls of dcfs/cache_mark.cc, for the proof of it: any may fail
// with any errno, and one that does changes nothing. (An open that fails may
// have made the file all the same, an unlink have removed it, and an fsync have
// written it.) Of the kernel the rest is trusted: that a name is found, made
// and taken away by these calls, and that after an fsync of a directory the
// disk has its names as they are.
// Pinned: FullDiskUnlinkFactsTest (kernel_facts_full_disk_unlink_test)
#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/mark_ghost.h"

namespace dcfs {

MarkGhost g_mark = {};

namespace {

constexpr std::string_view kMarkName = "db-recorded";
constexpr int kMark = 4;  // any other number than kMarkDirectory

int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

void CheckCall(bool on_directory) {
  Check(on_directory, "directory");
  Check(g_mark.error == 0, "a-call-after-a-failed-one");
  ++g_mark.calls;
}

void CheckNamed(DirFd dir, std::string_view name) {
  CheckCall(NumberOf(*dir.descriptor()) == kMarkDirectory);
  Check(name == kMarkName, "name");
}

absl::Status Fail(int error) {
  g_mark.error = error;
  return ErrnoToStatus(error, "");
}

// Any errno but `never`, which would say what is not so.
absl::Status FailWithAny(int never) {
  // MAX_ERRNO of include/linux/err.h.
  constexpr uint32_t kMaxErrno = 4095;
  auto error = static_cast<int>(Any32UpTo("errno", kMaxErrno));
  Assume(error != 0 && error != never);
  return Fail(error);
}

}  // namespace

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::Status CloseMark(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseMark(int *absl_nonnull fd) {
  if (*fd == kMark) --g_mark.open;
  *fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

using dcfs::Check;
using dcfs::Either;
using dcfs::g_mark;

absl::StatusOr<struct stat> BackingFstatat(DirFd dirfd,
                                           std::string_view pathname,
                                           int flags) {
  dcfs::CheckNamed(dirfd, pathname);
  Check(flags == AT_SYMLINK_NOFOLLOW, "flags");
  if (Either("fstatat")) return dcfs::FailWithAny(ENOENT);
  if (!g_mark.there) return ErrnoToStatus(ENOENT, "");
  struct stat found = {};
  return found;
}

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t mode) {
  dcfs::CheckNamed(dirfd, pathname);
  Check(flags == (O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC), "flags");
  // The database's (main.cc).
  constexpr mode_t kOwnersAlone = 0600;
  Check(mode == kOwnersAlone, "mode");
  bool fails = Either("openat");
  if (!fails || Either("made, though it failed")) {
    if (!g_mark.there) g_mark.maybe_there = true;
    g_mark.there = true;
  }
  if (fails) return dcfs::FailWithAny(0);
  ++g_mark.open;
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = dcfs::kMark;
  return fd;
}

absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags) {
  dcfs::CheckNamed(dirfd, path);
  Check(flags == 0, "flags");
  bool fails = Either("unlinkat");
  if (!fails && !g_mark.there) return ErrnoToStatus(ENOENT, "");
  if (!fails || Either("removed, though it failed")) {
    g_mark.there = false;
    g_mark.maybe_gone = true;
  }
  if (fails) return dcfs::FailWithAny(ENOENT);
  return absl::OkStatus();
}

absl::Status BackingFsync(const FileDescriptor &fd) {
  dcfs::CheckCall(dcfs::NumberOf(fd) == dcfs::kMarkDirectory);
  ++g_mark.fsyncs;
  if (Either("fsync")) return dcfs::FailWithAny(0);
  g_mark.maybe_there = g_mark.there;
  g_mark.maybe_gone = !g_mark.there;
  return absl::OkStatus();
}

}  // namespace bedrock
