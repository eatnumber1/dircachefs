// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/xfs_generation.h"

#include <asm-generic/int-ll64.h>
#include <sys/types.h>

#include <cstdint>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

// What xfsprogs' <xfs/xfs.h> defines for <xfs/xfs_fs.h> (typedef uint32_t
// prid_t, typedef off_t xfs_off_t); that one is not included, as it brings the
// GPL's <xfs/xfs_types.h> along.
// NOLINTBEGIN(readability-identifier-naming): xfsprogs' own type names.
using prid_t = uint32_t;
using xfs_off_t = off_t;
// NOLINTEND(readability-identifier-naming)

#include <xfs/xfs_fs.h>

namespace bedrock {

template <>
struct IoctlRequest<XFS_IOC_FSBULKSTAT_SINGLE> {
  static constexpr std::string_view kName = "XFS_IOC_FSBULKSTAT_SINGLE";
  using Argument = struct xfs_fsop_bulkreq *;
};

template <>
struct IoctlRequest<XFS_IOC_BULKSTAT> {
  static constexpr std::string_view kName = "XFS_IOC_BULKSTAT";
  using Argument = struct xfs_bulkstat_req *;
};

}  // namespace bedrock

namespace dcfs {

namespace {

// What xfs says of the inode `ino` (XfsGeneration, XfsSizeOnDisk).
absl::StatusOr<struct xfs_bstat> RecordOf(const FileDescriptor &fd,
                                          uint64_t ino) {
  struct xfs_bstat record = {};
  __u64 asked = ino;
  __s32 count = 0;
  // Zeroed whole and then filled: naming the members here would leave the hole
  // after icount unwritten, which MemorySanitizer reports.
  struct xfs_fsop_bulkreq request = xfs_fsop_bulkreq();
  request.lastip = &asked;
  request.icount = 1;
  request.ubuffer = &record;
  request.ocount = &count;
  RETURN_IF_ERROR(
      BackingIoctl<XFS_IOC_FSBULKSTAT_SINGLE>(fd, &request).status());
  return record;
}

}  // namespace

absl::StatusOr<uint32_t> XfsGeneration(const FileDescriptor &fd, uint64_t ino) {
  ASSIGN_OR_RETURN(struct xfs_bstat record, RecordOf(fd, ino));
  return record.bs_gen;
}

absl::StatusOr<uint64_t> XfsSizeOnDisk(const FileDescriptor &fd, uint64_t ino) {
  ASSIGN_OR_RETURN(struct xfs_bstat record, RecordOf(fd, ino));
  return static_cast<uint64_t>(record.bs_size);
}

absl::StatusOr<uint64_t> XfsRootInode(const FileDescriptor &fd) {
  // An xfs_bulkstat_req, whose last member is an array, with one record.
  struct {
    struct xfs_bulk_ireq header = {};
    struct xfs_bulkstat root = {};
  } request;
  request.header.ino = XFS_BULK_IREQ_SPECIAL_ROOT;
  request.header.flags = XFS_BULK_IREQ_SPECIAL;
  request.header.icount = 1;
  // (XFS_BULKSTAT_REQ_SIZE(1), whose macro lacks parentheses.)
  static_assert(sizeof(request) ==
                sizeof(request.header) + sizeof(struct xfs_bulkstat));
  RETURN_IF_ERROR(BackingIoctl<XFS_IOC_BULKSTAT>(
                      fd, reinterpret_cast<struct xfs_bulkstat_req *>(&request))
                      .status());
  return request.root.bs_ino;
}

}  // namespace dcfs
