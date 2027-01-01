// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mountpoints.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/file_handle.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

absl::StatusOr<MountpointsOnBacking> CheckMountpointsOnBacking(
    const BackingFilesystem &filesystem, const FileDescriptor &source_fd,
    std::span<const std::string> names) {
  constexpr unsigned int kIdentityMask = STATX_BASIC_STATS | STATX_BTIME;
  ASSIGN_OR_RETURN(struct statx source,
                   BackingStatx(source_fd, "", AT_EMPTY_PATH, kIdentityMask));
  MountpointsOnBacking found;
  for (const std::string &name : names) {
    // Not by O_DIRECTORY, which has an NFS client mount what the server has
    // there (fs/namei.c:follow_automount, Linux v6.18).
    // Pinned: NfsFactsTest.ACloneOfAnNfsMountAndOfItsAutomountedChild
    absl::StatusOr<FileDescriptor> dir =
        BackingOpenat(source_fd, name, O_PATH | O_NOFOLLOW);
    absl::StatusOr<struct statx> read =
        dir.ok() ? BackingStatx(*dir, "", AT_EMPTY_PATH, kIdentityMask)
                 : dir.status();
    if (read.ok() && !S_ISDIR(read->stx_mode)) {
      read = ErrnoToStatus(ENOTDIR, "it is none");
    }
    if (!read.ok()) {
      return MarkUsageError(InvalidArgumentErrorBuilder()
                            << "mountpoints=" << name
                            << " must name a directory in SOURCE's root, for "
                               "a mount to cover: "
                            << read.status());
    }
    struct statx stx = *read;
    ASSIGN_OR_RETURN(std::optional<std::string_view> names_not_kept,
                     WhyNamesCannotBeKept(filesystem, *dir, stx));
    if (IsBoundary(source, stx) || names_not_kept.has_value()) {
      found[name] = std::nullopt;
      continue;
    }
    ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(*dir));
    ASSIGN_OR_RETURN(uint64_t gen,
                     GenerationOf(filesystem, handle, *dir, stx.stx_mode));
    found[name] = MountpointOnBacking{
        .handle = std::move(handle), .backing_gen = gen, .stx = stx};
  }
  return found;
}

}  // namespace dcfs
