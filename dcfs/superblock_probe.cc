// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/superblock_probe.h"

#include <fcntl.h>
#include <linux/quota.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// The block special file's name in its tmpfs.
constexpr std::string_view kNode = "superblock";

}  // namespace

int SuperblockProbe::Ask(const FileDescriptor &node) {
  // By the descriptor's link in /proc/self/fd, as quotactl(2) takes none
  // (quotactl_fd(2)'s would be the mount's own and pin it). With no /proc the
  // answer is ENOENT, which proves nothing.
  return StatusToErrno(syscalls::quotactl(QCMD(Q_GETFMT, USRQUOTA),
                                          ProcFdPath(node), 0, nullptr));
}

absl::StatusOr<FileDescriptor> SuperblockProbe::MakeNode(
    uint32_t minor_number) {
  // Not MOUNT_ATTR_NODEV: quotactl refuses a special file on such a mount
  // (block/bdev.c:lookup_bdev, may_open_dev; Linux v6.12 and v7.3-rc7).
  // Pinned: MountFlagFactsTest.QuotactlTakesNoSpecialFileOfANodevMount
  ASSIGN_OR_RETURN(
      FileDescriptor tmpfs,
      MountDetached("tmpfs", MOUNT_ATTR_NOSUID | MOUNT_ATTR_NOEXEC));
  // FUSE mounts have an anonymous device: major 0.
  RETURN_IF_ERROR(BackingMknodat(tmpfs, kNode, S_IFBLK | S_IRUSR,
                                 makedev(0, minor_number)));
  return BackingOpenat(tmpfs, kNode, O_PATH | O_NOFOLLOW);
}

absl::StatusOr<FileDescriptor> SuperblockProbe::NodeOfALiveMount(
    uint32_t minor_number) {
  ASSIGN_OR_RETURN(FileDescriptor node, MakeNode(minor_number));
  if (int answer = Ask(node); answer != ENOSYS) {
    return FailedPreconditionErrorBuilder()
           << "quotactl(2) of the live mount's device number said "
           << ErrnoToErrorName(answer) << ", not ENOSYS";
  }
  return node;
}

SuperblockProbe SuperblockProbe::Of(uint32_t minor_number) {
  absl::StatusOr<FileDescriptor> node = NodeOfALiveMount(minor_number);
  if (!node.ok()) {
    LOG(WARNING) << "the stop will not tell whether this mount is gone, so a "
                    "file whose close the unmount overtook may be read again "
                    "by the next start: "
                 << node.status();
    return SuperblockProbe(std::nullopt);
  }
  return SuperblockProbe(*std::move(node));
}

bool SuperblockProbe::Gone() const {
  return node_.has_value() && Ask(*node_) == ENODEV;
}

}  // namespace dcfs
