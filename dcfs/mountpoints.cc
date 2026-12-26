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
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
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

namespace {

// A row that the cache has for a mountpoint, and its name.
struct MountpointRow {
  std::string name;
  InodeId id = 0;
};

// The rows that the cache has for the mountpoints (NoteMountpointsInCache). A
// name that it has as absent is forgotten.
absl::StatusOr<std::vector<MountpointRow>> FindMountpointRows(
    Context &ctx, const MountpointsOnBacking &found_on_backing) {
  std::vector<MountpointRow> rows;
  for (const auto &[name, on_backing] : found_on_backing) {
    ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, kRootInode, name));
    if (found.kind == LookupResult::Kind::kNegative) {
      LOG(INFO) << "dcfs.mountpoints: " << EscapeBytes(name)
                << " is a directory of SOURCE's root, which the cache had as "
                   "absent (made there while dcfs served the root): "
                   "forgetting that";
      RETURN_IF_ERROR(ForgetName(ctx, kRootInode, name));
    }
    // (0: no row, or a refused name with no stub.)
    if (found.id != 0) rows.push_back({.name = name, .id = found.id});
    if (!on_backing.has_value()) continue;
    ASSIGN_OR_RETURN(
        std::optional<InodeId> row,
        RowOfBackingObject(ctx, on_backing->handle, on_backing->backing_gen,
                           on_backing->stx));
    if (row.has_value()) rows.push_back({.name = name, .id = *row});
  }
  return rows;
}

}  // namespace

absl::Status NoteMountpointsInCache(
    Context &ctx, const MountpointsOnBacking &found_on_backing) {
  ASSIGN_OR_RETURN(std::vector<MountpointRow> rows,
                   FindMountpointRows(ctx, found_on_backing));
  for (const MountpointRow &row : rows) {
    RETURN_IF_ERROR(NoteMountpoint(ctx, row.name, row.id));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
