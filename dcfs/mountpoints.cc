// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mountpoints.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/sysmacros.h>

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
  ASSIGN_OR_RETURN(struct stat source, BackingFstat(source_fd));
  MountpointsOnBacking found;
  for (const std::string &name : names) {
    absl::StatusOr<FileDescriptor> dir =
        BackingOpenat(source_fd, name, O_PATH | O_NOFOLLOW | O_DIRECTORY);
    if (!dir.ok()) {
      return MarkUsageError(InvalidArgumentErrorBuilder()
                            << "dcfs.mountpoints=" << name
                            << " must name a directory in SOURCE's root, for "
                               "a mount to cover: "
                            << dir.status());
    }
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(*dir, "", AT_EMPTY_PATH, kIdentityMask));
    if (stx.stx_dev_major != major(source.st_dev) ||
        stx.stx_dev_minor != minor(source.st_dev)) {
      found[name] = std::nullopt;
      continue;
    }
    ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(*dir));
    ASSIGN_OR_RETURN(uint64_t gen, ReadGeneration(*dir, stx.stx_mode));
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
