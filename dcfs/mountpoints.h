// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNTPOINTS_H_
#define DCFS_MOUNTPOINTS_H_

#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"

namespace dcfs {

// What CheckMountpointsOnBacking found of a mountpoint on the backing: its
// identity as the cache records one (UpsertInode's), if it is on SOURCE's
// own device. A subvolume or a mount there is a stub or a covered
// directory, which has no inode row.
struct MountpointOnBacking {
  FileHandle handle;
  uint64_t backing_gen = 0;
  struct statx stx = {};
};

// What CheckMountpointsOnBacking found, by name: ordered, so that
// NoteMountpointsInCache's cache writes go in the order of the names, not of
// a hash seed (an absl hash table is seeded with an address, and so follows
// ASLR).
using MountpointsOnBacking =
    absl::btree_map<std::string, std::optional<MountpointOnBacking>>;

// dcfs.mountpoints' names (HelperOptions::mountpoints), before the cache is
// read: each must be a directory of SOURCE's root on the backing, which a
// mount can cover; a usage mistake otherwise. `filesystem` is SOURCE's
// (ProbeRoot's).
absl::StatusOr<MountpointsOnBacking> CheckMountpointsOnBacking(
    const BackingFilesystem &filesystem, const FileDescriptor &source_fd,
    std::span<const std::string> names);

// After Startup, before serving: notes the rows the cache has for each of
// dcfs.mountpoints' names (NoteMountpoint, which forgets what is cached below):
// the one its name leads to, and the same backing directory's if no name leads
// to it any more (a recovery reset the root's names), which an NFS handle could
// still reach. A name the cache knows as absent, made since on the backing, is
// forgotten: its first lookup finds it. Then closes them (CloseOnly), at the
// first start with such a name after one sync of the backing; a row that
// Startup could not decide (ListKeptRows) stays for good then, as the name of
// its object may be there.
absl::Status NoteMountpointsInCache(
    Context &ctx, const MountpointsOnBacking &found_on_backing);

}  // namespace dcfs

#endif  // DCFS_MOUNTPOINTS_H_
