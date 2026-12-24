// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mountpoints.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/status.h"

namespace dcfs {

absl::StatusOr<MountpointsOnBacking> CheckMountpointsOnBacking(
    const FileDescriptor &source_fd, std::span<const std::string> names) {
  constexpr unsigned int kIdentityMask = STATX_BASIC_STATS | STATX_BTIME;
  ASSIGN_OR_RETURN(struct statx source,
                   BackingStatx(source_fd, "", AT_EMPTY_PATH, kIdentityMask));
  ASSIGN_OR_RETURN(struct statfs sfs, BackingFstatfs(source_fd));
  // Only for whether it has generations, which no kernel release changes.
  BackingFilesystem filesystem = BackingFilesystemFor(
      static_cast<int64_t>(sfs.f_type), /*kernel_release=*/"");
  MountpointsOnBacking found;
  for (const std::string &name : names) {
    // Not by O_DIRECTORY, which has an NFS client mount what the server has
    // there (fs/namei.c:follow_automount, Linux v6.18).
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
                            << "dcfs.mountpoints=" << name
                            << " must name a directory in SOURCE's root, for "
                               "a mount to cover: "
                            << read.status());
    }
    struct statx stx = *read;
    if (IsBoundary(source, stx)) {
      found[name] = std::nullopt;
      continue;
    }
    ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(*dir));
    ASSIGN_OR_RETURN(uint64_t gen,
                     GenerationOf(filesystem, *dir, stx.stx_mode));
    found[name] = MountpointOnBacking{
        .handle = std::move(handle), .backing_gen = gen, .stx = stx};
  }
  return found;
}

absl::Status NoteMountpointsInCache(
    Context &ctx, const MountpointsOnBacking &found_on_backing) {
  for (const auto &[name, on_backing] : found_on_backing) {
    ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, kRootInode, name));
    if (found.kind == LookupResult::Kind::kNegative) {
      LOG(INFO) << "dcfs.mountpoints: " << EscapeBytes(name)
                << " is a directory of SOURCE's root, which the cache had as "
                   "absent (made there while dcfs served the root): "
                   "forgetting that";
      RETURN_IF_ERROR(ForgetName(ctx, kRootInode, name));
    }
    RETURN_IF_ERROR(NoteMountpoint(ctx, name, found.id));
    if (!on_backing.has_value()) continue;
    ASSIGN_OR_RETURN(
        std::optional<InodeId> row,
        RowOfBackingObject(ctx, on_backing->handle, on_backing->backing_gen,
                           on_backing->stx));
    if (row.has_value()) RETURN_IF_ERROR(NoteMountpoint(ctx, name, *row));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
