// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/handle_identity.h"

#include <asm-generic/errno.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "dcfs/file_handle.h"

namespace dcfs {
namespace {

// The layouts, in the machine's byte order and with no padding. None is UAPI
// (docs/rules/style/no-uapi-copies.md); all read at Linux v6.18.

// include/linux/exportfs.h:fid_type, FILEID_INO32_GEN: a 32-bit inode number
// and the generation. ext4's, and xfs's on a mount with inode32.
// Pinned: XfsBulkstatTest.AnInode32MountHasTheShortHandle
constexpr int kFileidIno32Gen = 1;
constexpr size_t kIno32GenBytes = 8;
// fs/xfs/xfs_export.h:xfs_fid64, FILEID_INO32_GEN | XFS_FILEID_TYPE_64FLAG: a
// 64-bit inode number and the generation.
// Pinned: HandleBytesTest.TheHandleHoldsTheInodeNumberAndTheGenerationOfTheFile
constexpr int kFileidXfs64 = 0x81;
constexpr size_t kXfs64Bytes = 12;
// fs/btrfs/export.h:btrfs_fid, FILEID_BTRFS_WITHOUT_PARENT, up to its parent's
// fields (fs/btrfs/export.c:BTRFS_FID_SIZE_NON_CONNECTABLE): the objectid, the
// tree's id and the generation.
// Pinned: HandleBytesTest.TheHandleHoldsTheInodeNumberAndTheGenerationOfTheFile
constexpr int kFileidBtrfsWithoutParent = 0x4d;
constexpr size_t kBtrfsBytes = 20;

// Takes a T off the front of `bytes`, which holds one.
template <typename T>
T Take(std::span<const uint8_t> &bytes) {
  std::array<uint8_t, sizeof(T)> raw{};
  std::ranges::copy(bytes.first(raw.size()), raw.begin());
  bytes = bytes.subspan(raw.size());
  return std::bit_cast<T>(raw);
}

template <typename T>
void Append(FileHandle &handle, T value) {
  auto raw = std::bit_cast<std::array<uint8_t, sizeof(T)>>(value);
  handle.bytes.insert(handle.bytes.end(), raw.begin(), raw.end());
}

bool HasLayout(const FileHandle &handle, int type, size_t bytes) {
  return handle.handle_type == type && handle.bytes.size() == bytes;
}

}  // namespace

absl::StatusOr<HandleIdentity> ReadHandle(HandleFormat format,
                                          const FileHandle &handle) {
  std::span<const uint8_t> bytes = handle.bytes;
  HandleIdentity identity;
  if (format == HandleFormat::kBtrfs) {
    if (HasLayout(handle, kFileidBtrfsWithoutParent, kBtrfsBytes)) {
      identity.ino = Take<uint64_t>(bytes);
      identity.tree_id = Take<uint64_t>(bytes);
      identity.generation = Take<uint32_t>(bytes);
      return identity;
    }
  } else if (HasLayout(handle, kFileidIno32Gen, kIno32GenBytes)) {
    identity.ino = Take<uint32_t>(bytes);
    identity.generation = Take<uint32_t>(bytes);
    return identity;
  } else if (format == HandleFormat::kXfs &&
             HasLayout(handle, kFileidXfs64, kXfs64Bytes)) {
    identity.ino = Take<uint64_t>(bytes);
    identity.generation = Take<uint32_t>(bytes);
    return identity;
  }
  return InvalidArgumentErrorBuilder()
         << "a file handle of type " << handle.handle_type << " and "
         << handle.bytes.size() << " bytes is not one of SOURCE's filesystem";
}

absl::StatusOr<FileHandle> MakeHandle(HandleFormat format,
                                      const HandleIdentity &identity) {
  FileHandle handle;
  switch (format) {
    case HandleFormat::kExt4:
      if (identity.ino > std::numeric_limits<uint32_t>::max()) {
        return ErrnoToStatus(
            ESTALE, absl::StrCat("too large for ext4: inode ", identity.ino));
      }
      handle.handle_type = kFileidIno32Gen;
      Append(handle, static_cast<uint32_t>(identity.ino));
      break;
    case HandleFormat::kXfs:
      // Every mount opens this one, whichever it gives out
      // (fs/xfs/xfs_export.c:xfs_fs_fh_to_dentry).
      // Pinned: XfsBulkstatTest.AnInode32MountHasTheShortHandle
      handle.handle_type = kFileidXfs64;
      Append(handle, identity.ino);
      break;
    case HandleFormat::kBtrfs:
      return MakeBtrfsHandle(identity);
  }
  Append(handle, identity.generation);
  return handle;
}

FileHandle MakeBtrfsHandle(const HandleIdentity &identity) {
  FileHandle handle{.handle_type = kFileidBtrfsWithoutParent, .bytes = {}};
  Append(handle, identity.ino);
  Append(handle, identity.tree_id);
  Append(handle, identity.generation);
  return handle;
}

}  // namespace dcfs
