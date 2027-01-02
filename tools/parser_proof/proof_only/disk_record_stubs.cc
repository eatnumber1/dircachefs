// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the disk has of one file: btrfs's search of a tree
// (fs/btrfs/ioctl.c:btrfs_ioctl_tree_search, Linux v6.18), which finds the
// inode's item, none, or fails with any errno; and XfsSizeOnDisk, which reads a
// field of what xfs answers, or fails with any errno.
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/xfs_generation.h"
#include "tools/parser_proof/disk_record_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

DiskRecordGhost g_disk_record;

namespace {

int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}

// Any failure, or none.
absl::Status Asked() {
  ++g_disk_record.asked;
  if (!Either("ask-fails")) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_disk_record.failed = Inlined(failed);
  return failed;
}

}  // namespace

absl::StatusOr<uint64_t> XfsSizeOnDisk(const FileDescriptor &fd, uint64_t ino) {
  Check(g_disk_record.xfs, "xfs-asked-of-btrfs");
  Check(NumberOf(fd) == kRootFd && ino == kAskedIno, "another-inode");
  absl::Status asked = Asked();
  if (!asked.ok()) return asked;
  return g_disk_record.size;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.

// (bedrock/syscalls.cc has it so: the number, and -1 is the errno.)
absl::StatusOr<int>
CallWithFd(const FileDescriptor &fd, absl::FunctionRef<int(int)> call, std::string_view) __asm__(
    "_ZN7bedrock8syscalls12call_with_fdERKNS_14FileDescriptorEN4absl12l"
    "ts_2026081711FunctionRefIFiiEEENSt3__117basic_string_viewIcNS9_11ch"
    "ar_traitsIcEEEE");
absl::StatusOr<int> CallWithFd(const FileDescriptor &fd,
                               absl::FunctionRef<int(int)> call,
                               std::string_view) {
  absl::Status asked = Asked();
  if (!asked.ok()) return asked;
  return call(NumberOf(fd));
}

int Ioctl(int fd, uint64_t request,
          void *absl_nonnull argument) __asm__("ioctl");
int Ioctl(int fd, uint64_t request, void *absl_nonnull argument) {
  Check(!g_disk_record.xfs, "btrfs-asked-of-xfs");
  Check(fd == kRootFd && request == BTRFS_IOC_TREE_SEARCH, "another-request");
  auto &args = *static_cast<struct btrfs_ioctl_search_args *>(argument);
  // Else it would find nothing, or what is no item of the inode.
  Check(args.key.tree_id == 0 && args.key.min_objectid == kAskedIno &&
            args.key.max_objectid == kAskedIno &&
            args.key.min_type == BTRFS_INODE_ITEM_KEY &&
            args.key.max_type == BTRFS_INODE_ITEM_KEY,
        "another-inode");
  Check(args.key.min_offset == 0 && args.key.max_offset == UINT64_MAX &&
            args.key.min_transid == 0 && args.key.max_transid == UINT64_MAX &&
            args.key.nr_items == 1,
        "another-item");
  g_disk_record.no_item = Either("no-item");
  args.key.nr_items = g_disk_record.no_item ? 0 : 1;
  if (g_disk_record.no_item) return 0;
  // Little-endian on the disk, as every architecture that crux knows.
  struct btrfs_inode_item item = {};
  item.size = g_disk_record.size;
  item.mtime.sec = static_cast<uint64_t>(g_disk_record.mtime_sec);
  item.mtime.nsec = g_disk_record.mtime_nsec;
  item.ctime.sec = static_cast<uint64_t>(g_disk_record.ctime_sec);
  item.ctime.nsec = g_disk_record.ctime_nsec;
  auto bytes = std::bit_cast<std::array<char, sizeof(item)>>(item);
  std::ranges::copy(bytes,
                    std::span(args.buf)
                        .subspan<sizeof(struct btrfs_ioctl_search_header)>()
                        .begin());
  return 0;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
