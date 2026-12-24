// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether statmount(2) shows a mount as lazytime
// (docs/plan/notes/sync-timer-design-2026-12-23.md, "On a `lazytime` mount"):
// the superblock flags it returns carry MS_LAZYTIME for a mount made with the
// option and not for one made without
// (fs/namespace.c:statmount_sb_basic, Linux v6.18: sb_flags is s_flags masked
// to SB_RDONLY, SB_SYNCHRONOUS, SB_DIRSYNC and SB_LAZYTIME). vdc is a plain
// ext4, mounted by the test.

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_LAZYTIME)

#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;

// The unique mount id of the mount `fd` was opened through.
absl::StatusOr<uint64_t> MountId(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_MNT_ID_UNIQUE));
  if ((stx.stx_mask & STATX_MNT_ID_UNIQUE) == 0) {
    return absl::InternalError("statx gave no STATX_MNT_ID_UNIQUE");
  }
  return stx.stx_mnt_id;
}

// Whether the superblock flags statmount shows for vdc mounted with `options`
// have MS_LAZYTIME.
absl::StatusOr<bool> ShowsLazytime(const std::string &options) {
  ASSIGN_OR_RETURN(std::string mount_point,
                   syscalls::mkdtemp(absl::StrCat(TestTmp(), "/lazy_XXXXXX")));
  RETURN_IF_ERROR(
      BackingMount("/dev/vdc", mount_point, "ext4", 0, options.c_str()));
  absl::StatusOr<bool> shown = false;
  {
    ASSIGN_OR_RETURN(
        FileDescriptor root,
        BackingOpenat(DirFd::Cwd(), mount_point, O_RDONLY | O_DIRECTORY));
    absl::StatusOr<uint64_t> id = MountId(root);
    if (!id.ok()) {
      shown = id.status();
    } else {
      absl::StatusOr<uint32_t> flags = StatmountSuperblockFlags(*id);
      shown = flags.ok() ? absl::StatusOr<bool>((*flags & MS_LAZYTIME) != 0)
                         : absl::StatusOr<bool>(flags.status());
    }
  }
  RETURN_IF_ERROR(BackingUmount2(mount_point, 0));
  return shown;
}

TEST(StatmountLazytimeTest, ShowsLazytimeOfAMountMadeWithItAndNotWithout) {
  EXPECT_THAT(ShowsLazytime("lazytime"), IsOkAndHolds(true));
  EXPECT_THAT(ShowsLazytime(""), IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs
