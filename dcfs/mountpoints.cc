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

#include "absl/algorithm/container.h"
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

// Makes what dcfs has changed on the backing durable, as far as a syncfs can.
// Once for each new name, at a start (as a fresh cache's, SyncIfOwed), and
// always: the dirty table, whose rows a sync point syncs one by one, cannot
// tell what is still on its way, as the row of a directory forgotten below a
// mountpoint goes with no proof. An error too while the fsync of a directory
// has failed, where that is told once (FsyncTellsOnce): a syncfs that succeeds
// then says nothing of its names. What a power loss brings back all the same
// (an ext4 whose journal stopped while idle, an error told before) has its only
// name below the mountpoint, and rows of such dcfs forgets by design.
absl::Status MakeDurable(Context &ctx) {
  RETURN_IF_ERROR(SyncBacking(ctx));
  if (!FsyncTellsOnce(ctx, S_IFDIR)) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool failed, HasFailedDirectory(ctx));
  if (!failed) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "a directory may not have been written since the machine started";
}

// Closes the mountpoints' directories `now` (formal/gone_rows.tla, Close), what
// is below them forgotten. A name the cache lost may be there again after a
// power loss, until the backing is synced (MakeDurable). If that fails, only
// those `closed` before stay so, and the next start tries again.
absl::Status CloseMountpoints(Context &ctx, std::vector<InodeId> now,
                              std::span<const InodeId> closed, bool any_new) {
  if (any_new) {
    if (absl::Status durable = MakeDurable(ctx); !durable.ok()) {
      LOG(WARNING) << "dcfs.mountpoints: could not sync the backing for a new "
                      "name (the next start tries again): "
                   << durable;
      std::erase_if(now, [&](InodeId dir) {
        return !absl::c_linear_search(closed, dir);
      });
    }
  }
  return CloseOnly(ctx, now);
}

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
    rows.push_back({.name = name, .id = found.id});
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
  std::vector<InodeId> closed = ctx.mountpoints.closed;
  if (rows.empty() && closed.empty()) return absl::OkStatus();
  std::vector<InodeId> now;
  for (const MountpointRow &row : rows) {
    // (None, or a stub: nothing is cached below either.)
    if (row.id > kRootInode && !absl::c_linear_search(now, row.id)) {
      now.push_back(row.id);
    }
  }
  bool any_new = absl::c_any_of(
      now, [&](InodeId dir) { return !absl::c_linear_search(closed, dir); });
  if (any_new) RETURN_IF_ERROR(ForgetEveryRemoval(ctx));
  for (const MountpointRow &row : rows) {
    RETURN_IF_ERROR(NoteMountpoint(ctx, row.name, row.id));
  }
  if (now == closed) return absl::OkStatus();
  return CloseMountpoints(ctx, std::move(now), closed, any_new);
}

}  // namespace dcfs
