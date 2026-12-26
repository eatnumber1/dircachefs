// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which file with no name can get one: only one made with O_TMPFILE that has
// had none yet (fs/namei.c:vfs_link: a link count of 0 without I_LINKABLE is
// ENOENT; Linux v6.12, v6.18 and v7.3). dcfs takes every relinked file for one
// that was born with a writable open (dcfs/metadata_cache.cc:ReinstateInode),
// which only that makes true. And by which call a user without capabilities can
// link a file that root's descriptor names. Natively on ext4, xfs and btrfs, no
// dcfs.
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/stat.h>

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr mode_t kMode = 0600;
constexpr mode_t kDirMode = 0755;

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
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mount_point_, AT_REMOVEDIR),
                IsOk());
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(mount_point_, "/", name);
  }
  // The two ways to name an open file for linkat(2): its /proc link, and the
  // descriptor itself.
  absl::Status LinkByProc(const FileDescriptor &fd, std::string_view name) {
    return BackingLinkat(DirFd::kCwd, ProcFdPath(fd), DirFd::kCwd, In(name),
                         AT_SYMLINK_FOLLOW);
  }
  absl::Status LinkByDescriptor(const FileDescriptor &fd,
                                std::string_view name) {
    return BackingLinkat(fd, "", DirFd::kCwd, In(name), AT_EMPTY_PATH);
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
                         BackingOpenat(DirFd::kCwd, In("f"), flags));
    ASSERT_THAT(LinkByProc(fd, "by_proc"), IsOk());
    ASSERT_THAT(LinkByDescriptor(fd, "by_descriptor"), IsOk());
    for (std::string_view name : {"f", "by_proc", "by_descriptor"}) {
      ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, In(name), 0), IsOk());
    }
    ExpectNoNameFor(fd);
  }
}

// The writable open it was born with may have ended before it gets its name.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, ATmpfileGetsItsFirstNameWithNoWriterLeft) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, mount_point_, O_TMPFILE | O_RDWR, kMode));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, ProcFdPath(writer), O_PATH));
  writer = FileDescriptor();
  ASSERT_THAT(LinkByProc(fd, "first"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, In("first"), 0), IsOk());
  ExpectNoNameFor(fd);
}

// O_TMPFILE needs a descriptor open for writing (fs/open.c:build_open_flags),
// and with O_EXCL the file never gets a name.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, ATmpfileGetsItsFirstNameAndNoneAfterIt) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, mount_point_, O_TMPFILE | O_RDWR, kMode));
  ASSERT_THAT(LinkByProc(fd, "first"), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, In("first"), 0), IsOk());
  ExpectNoNameFor(fd);

  absl::Status read_only =
      BackingOpenat(DirFd::kCwd, mount_point_, O_TMPFILE | O_RDONLY, kMode)
          .status();
  EXPECT_EQ(StatusToErrno(read_only), EINVAL) << read_only;
  ASSERT_OK_AND_ASSIGN(FileDescriptor exclusive,
                       BackingOpenat(DirFd::kCwd, mount_point_,
                                     O_TMPFILE | O_EXCL | O_RDWR, kMode));
  ExpectNoNameFor(exclusive);
}

// A daemon that opened the descriptor as root and has taken on a user's
// filesystem ids for the call. AT_EMPTY_PATH asks for the very credentials that
// opened the descriptor, or CAP_DAC_READ_SEARCH (fs/namei.c:path_init), which
// the switch takes out. The /proc link asks for neither: a process may follow
// its own (fs/proc/fd.c:proc_fd_permission), whoever it acts as (Linux v6.12,
// v6.18 and v7.3).
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(RelinkFactsTest, AUserLinksWhatRootOpenedByItsProcLinkAlone) {
  ASSERT_THAT(WriteFile(In("f"), "x"), IsOk());
  ASSERT_THAT(BackingSymlinkat("nowhere", DirFd::kCwd, In("s")), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, In("alices"), kDirMode), IsOk());
  for (std::string_view name : {"f", "s", "alices"}) {
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, In(name), kAliceUid, kAliceGid,
                                AT_SYMLINK_NOFOLLOW),
                IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, BackingOpenat(DirFd::kCwd, In("f"),
                                                          O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor symlink,
      BackingOpenat(DirFd::kCwd, In("s"), O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, mount_point_, O_TMPFILE | O_RDWR, kMode));
  ASSERT_THAT(BackingFchownat(writer, "", kAliceUid, kAliceGid, AT_EMPTY_PATH),
              IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor tmpfile,
                       BackingOpenat(DirFd::kCwd, ProcFdPath(writer), O_PATH));
  auto errno_name = [](const absl::Status &status) {
    return status.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(status));
  };
  auto link_each_way =
      [&](const FileDescriptor &fd,
          std::string_view name) -> absl::StatusOr<std::string> {
    return InChild([&]() -> absl::StatusOr<std::string> {
      RETURN_IF_ERROR(syscalls::setfsgid(kAliceGid));
      RETURN_IF_ERROR(syscalls::setgroups({}));
      RETURN_IF_ERROR(syscalls::setfsuid(kAliceUid));
      std::string in_alices = absl::StrCat("alices/", name);
      std::string by_descriptor = errno_name(LinkByDescriptor(fd, in_alices));
      std::string by_proc = errno_name(LinkByProc(fd, in_alices));
      ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
      sets.effective.Add(CAP_DAC_READ_SEARCH);
      RETURN_IF_ERROR(syscalls::capset(sets));
      return absl::StrCat(
          "descriptor ", by_descriptor, ", proc ", by_proc, ", capable ",
          errno_name(LinkByDescriptor(fd, absl::StrCat(in_alices, "-again"))));
    });
  };
  constexpr std::string_view kWant = "descriptor ENOENT, proc ok, capable ok";
  EXPECT_THAT(link_each_way(file, "f"), IsOkAndHolds(kWant));
  EXPECT_THAT(link_each_way(symlink, "s"), IsOkAndHolds(kWant));
  EXPECT_THAT(link_each_way(tmpfile, "tmpfile"), IsOkAndHolds(kWant));
  // The link is of the symlink itself, not of what it names.
  ASSERT_OK_AND_ASSIGN(
      struct stat linked,
      BackingFstatat(DirFd::kCwd, In("alices/s"), AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISLNK(linked.st_mode));
}

}  // namespace
}  // namespace dcfs
