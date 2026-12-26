// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FS_IOC_SETFLAGS on btrfs changes an xattr too (fs/btrfs/ioctl.c:
// btrfs_fileattr_set, Linux v6.18): what dcfs's
// BackingFilesystem::xattrs_of_flags rests on (row F3224).
#include <fcntl.h>
#include <linux/fs.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FS_IOC_SETFLAGS)
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/shown_xattrs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

absl::Status SetFlags(const std::string &path, int flags) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

TEST(BtrfsPropertyFactsTest, TheCompressedFlagIsAnXattrToo) {
  std::string file = absl::StrCat(TestTmp(), "/f");
  ASSERT_THAT(WriteFile(file), IsOk());
  ASSERT_THAT(SetFlags(file, FS_COMPR_FL), IsOk());
  EXPECT_THAT(XattrNamesOf(file),
              IsOkAndHolds(ElementsAre("btrfs.compression")));
  ASSERT_THAT(SetFlags(file, 0), IsOk());
  EXPECT_THAT(XattrNamesOf(file), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
