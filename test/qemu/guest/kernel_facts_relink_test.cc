// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which file with no name can get one: only one made with O_TMPFILE that has
// had none yet (fs/namei.c:vfs_link: a link count of 0 without I_LINKABLE is
// ENOENT; Linux v6.12, v6.18 and v7.3). dcfs takes every relinked file for one
// that was born with a writable open (dcfs/metadata_cache.cc:ReinstateInode),
// which only that makes true. Natively on ext4, xfs and btrfs, no dcfs.
#include <fcntl.h>

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr mode_t kMode = 0600;

// A disk by its LUN: the kernel's own names differ from boot to boot.
struct Disk {
  std::string device;
  std::string fstype;
};

class RelinkFactsTest : public testing::TestWithParam<Disk> {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(TestTmp(), "/", GetParam().fstype);
    ASSERT_THAT(Mkdir(mount_point_), IsOk());
    ASSERT_THAT(BackingMount(GetParam().device.c_str(), mount_point_,
                             GetParam().fstype.c_str(), 0, ""),
                IsOk());
    mounted_ = true;
  }
  void TearDown() override {
    if (!mounted_) return;
    EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), mount_point_, AT_REMOVEDIR),
                IsOk());
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(mount_point_, "/", name);
  }
  // The two ways to name an open file for linkat(2): its /proc link, and the
  // descriptor itself.
  absl::Status LinkByProc(const FileDescriptor &fd, std::string_view name) {
    return BackingLinkat(DirFd::Cwd(), ProcFdPath(fd), DirFd::Cwd(), In(name),
                         AT_SYMLINK_FOLLOW);
  }
  absl::Status LinkByDescriptor(const FileDescriptor &fd,
                                std::string_view name) {
    return BackingLinkat(fd, "", DirFd::Cwd(), In(name), AT_EMPTY_PATH);
  }
  void ExpectNoNameFor(const FileDescriptor &fd) {
    absl::Status by_proc = LinkByProc(fd, "again");
    EXPECT_EQ(StatusToErrno(by_proc), ENOENT) << by_proc;
    absl::Status by_descriptor = LinkByDescriptor(fd, "again");
    EXPECT_EQ(StatusToErrno(by_descriptor), ENOENT) << by_descriptor;
  }

  std::string mount_point_;
  bool mounted_ = false;
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    EachFilesystem, RelinkFactsTest,
    testing::Values(Disk{.device = "/dev/dcfs-scsi/sda", .fstype = "ext4"},
                    Disk{.device = "/dev/dcfs-scsi/sdb", .fstype = "xfs"},
                    Disk{.device = "/dev/dcfs-scsi/sdc", .fstype = "btrfs"}),
    [](const testing::TestParamInfo<Disk> &param) {
      return param.param.fstype;
    });

// Whatever holds it open. While it has a name both calls link it, so the
// refusal is of the lost name and not of the call.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, AFileWhoseLastNameWentGetsNoOther) {
  for (int flags : {O_RDONLY, O_RDWR, O_PATH}) {
    SCOPED_TRACE(flags);
    ASSERT_THAT(WriteFile(In("f"), "x"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), In("f"), flags));
    ASSERT_THAT(LinkByProc(fd, "by_proc"), IsOk());
    ASSERT_THAT(LinkByDescriptor(fd, "by_descriptor"), IsOk());
    for (std::string_view name : {"f", "by_proc", "by_descriptor"}) {
      ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), In(name), 0), IsOk());
    }
    ExpectNoNameFor(fd);
  }
}

// The writable open it was born with may have ended before it gets its name.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, ATmpfileGetsItsFirstNameWithNoWriterLeft) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::Cwd(), mount_point_, O_TMPFILE | O_RDWR, kMode));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::Cwd(), ProcFdPath(writer), O_PATH));
  writer = FileDescriptor();
  ASSERT_THAT(LinkByProc(fd, "first"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), In("first"), 0), IsOk());
  ExpectNoNameFor(fd);
}

// O_TMPFILE needs a descriptor open for writing (fs/open.c:build_open_flags),
// and with O_EXCL the file never gets a name.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, ATmpfileGetsItsFirstNameAndNoneAfterIt) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), mount_point_, O_TMPFILE | O_RDWR, kMode));
  ASSERT_THAT(LinkByProc(fd, "first"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), In("first"), 0), IsOk());
  ExpectNoNameFor(fd);

  absl::Status read_only =
      BackingOpenat(DirFd::Cwd(), mount_point_, O_TMPFILE | O_RDONLY, kMode)
          .status();
  EXPECT_EQ(StatusToErrno(read_only), EINVAL) << read_only;
  ASSERT_OK_AND_ASSIGN(FileDescriptor exclusive,
                       BackingOpenat(DirFd::Cwd(), mount_point_,
                                     O_TMPFILE | O_EXCL | O_RDWR, kMode));
  ExpectNoNameFor(exclusive);
}

}  // namespace
}  // namespace dcfs
