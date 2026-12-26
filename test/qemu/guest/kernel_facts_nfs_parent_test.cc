// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts: whether a file that a program has open can be renamed from its
// directory to the one above, where the directory is the root of a btrfs
// subvolume, or has a project (quota) that files made in it inherit; on the
// server's file system itself, and by a client that has it over NFS. dcfs
// means to move the hidden names of removed files that way when their
// directory goes (F1628).
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// Any two projects.
constexpr uint32_t kProject = 7;
constexpr uint32_t kOtherProject = 8;

absl::StatusOr<FileDescriptor> OpenDirectory(const std::string &path) {
  return BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY);
}

// Whether what is made in a directory gets its project.
enum class Inherited : bool { kNo, kYes };

absl::Status SetProject(const std::string &directory, uint32_t project,
                        Inherited inherited = Inherited::kYes) {
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(directory));
  struct fsxattr attr = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attr).status());
  attr.fsx_projid = project;
  if (inherited == Inherited::kYes) attr.fsx_xflags |= FS_XFLAG_PROJINHERIT;
  return BackingIoctl<FS_IOC_FSSETXATTR>(fd, &attr).status();
}

absl::StatusOr<uint32_t> ProjectOf(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  struct fsxattr attr = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_FSGETXATTR>(fd, &attr).status());
  return attr.fsx_projid;
}

absl::Status MakeSubvolume(const std::string &parent, std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(parent));
  struct btrfs_ioctl_vol_args args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(fd, &args).status();
}

// Renames the file "f" in "d" of `parent` to `parent` while it is open, and
// returns the rename's errno, 0 if it was done. Fails unless the file is then
// where that says, and readable by the descriptor. Removes it.
absl::StatusOr<int> MoveAnOpenFileUp(const std::string &parent) {
  std::string from = absl::StrCat(parent, "/d/f");
  std::string to = absl::StrCat(parent, "/f");
  ASSIGN_OR_RETURN(FileDescriptor held,
                   BackingOpenat(DirFd::Cwd(), from, O_RDONLY));
  int error =
      StatusToErrno(BackingRenameat2(DirFd::Cwd(), from, DirFd::Cwd(), to, 0));
  EXPECT_THAT(ReadFileToString(error == 0 ? to : from),
              IsOkAndHolds("content"));
  EXPECT_THAT(ReadAllFrom(held), IsOkAndHolds("content"));
  // Else the unlink could be one more rename (ExpectAnOpenFileStays).
  RETURN_IF_ERROR(held.Close());
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::Cwd(), error == 0 ? to : from, 0));
  return error;
}

// A disk of the server, exported whole, and an NFSv4.2 mount of it.
class NfsParentTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    SuiteStatus() = stack.status();
    if (stack.ok()) StackPointer() = *std::move(stack);
  }
  static void TearDownTestSuite() { StackPointer().reset(); }

  void SetUp() override { ASSERT_THAT(SuiteStatus(), IsOk()); }

  void ServeDevice(const std::string &device, const std::string &fstype) {
    ASSERT_THAT(Mkdir(Server()), IsOk());
    ASSERT_THAT(
        BackingMount(device.c_str(), Server(), fstype.c_str(), 0, nullptr),
        IsOk());
    ASSERT_NO_FATAL_FAILURE(Serve());
  }
  // The test's own disk, which EnterDebian mounts at kSrc.
  void ServeTestDisk() {
    ASSERT_THAT(Mkdir(Server()), IsOk());
    ASSERT_THAT(BackingMount(Outside(kSrc).c_str(), Server(), nullptr, MS_BIND,
                             nullptr),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(Serve());
  }

  // Exports what is mounted at Server(), and mounts it at Client().
  void Serve() {
    disk_mounted_ = true;
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          absl::StrCat("rw,sync,no_subtree_check,",
                                       "no_root_squash,fsid=", kFsid),
                          absl::StrCat("127.0.0.1:", kExport)}),
                IsOk());
    ASSERT_THAT(Mkdir(Client()), IsOk());
    ASSERT_THAT(
        InDebian(Command(
            "/bin/mount",
            NfsMountArgs(NfsClientVersion::kV42,
                         absl::StrCat("127.0.0.1:", kExport), kMount, ""))),
        IsOk());
    client_mounted_ = true;
  }

  void TearDown() override {
    if (client_mounted_) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kMount)}), IsOk());
      EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Client(), AT_REMOVEDIR),
                  IsOk());
    }
    if (disk_mounted_) {
      EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-u",
                            absl::StrCat("127.0.0.1:", kExport)}),
                  IsOk());
      EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-f"}), IsOk());
      // Detached: nfsd keeps references to what it served, as cthon04_test.h's
      // StopNfsd says.
      EXPECT_THAT(BackingUmount2(Server(), MNT_DETACH), IsOk());
      EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), Server(), AT_REMOVEDIR),
                  IsOk());
    }
  }

  // Makes the directory `parent` with "d" in it, and `prepare`s them. Expects
  // the move of an open file, which that or else this made in "d", up to
  // `parent` to end with `error`, on the server's file system and through the
  // client.
  static void ExpectMove(
      std::string_view name, int error,
      absl::FunctionRef<absl::Status(const std::string &)> prepare) {
    for (bool nfs : {false, true}) {
      std::string own_name = absl::StrCat(name, nfs ? "_nfs" : "");
      SCOPED_TRACE(own_name);
      std::string parent = absl::StrCat(Server(), "/", own_name);
      ASSERT_THAT(Mkdir(parent), IsOk());
      ASSERT_THAT(prepare(parent), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(parent, "/d/f"), "content"), IsOk());
      EXPECT_THAT(MoveAnOpenFileUp(
                      absl::StrCat(nfs ? Client() : Server(), "/", own_name)),
                  IsOkAndHolds(error));
    }
  }

  // The moves where the file or a directory has a project: only a parent that
  // hands its project down refuses, and it compares the file's.
  static void ExpectProjectsMoves() {
    ExpectMove("ds_alone", 0, [](const std::string &parent) -> absl::Status {
      std::string d = absl::StrCat(parent, "/d");
      RETURN_IF_ERROR(Mkdir(d));
      RETURN_IF_ERROR(SetProject(d, kProject));
      RETURN_IF_ERROR(WriteFile(absl::StrCat(d, "/f")));
      EXPECT_THAT(ProjectOf(absl::StrCat(d, "/f")), IsOkAndHolds(kProject));
      return absl::OkStatus();
    });
    ExpectMove("one", 0, [](const std::string &parent) -> absl::Status {
      RETURN_IF_ERROR(SetProject(parent, kProject));
      return Mkdir(absl::StrCat(parent, "/d"));
    });
    ExpectMove("two", EXDEV, [](const std::string &parent) -> absl::Status {
      RETURN_IF_ERROR(SetProject(parent, kOtherProject));
      RETURN_IF_ERROR(Mkdir(absl::StrCat(parent, "/d")));
      return SetProject(absl::StrCat(parent, "/d"), kProject);
    });
    ExpectMove(
        "two_not_handed_down", 0,
        [](const std::string &parent) -> absl::Status {
          RETURN_IF_ERROR(SetProject(parent, kOtherProject, Inherited::kNo));
          RETURN_IF_ERROR(Mkdir(absl::StrCat(parent, "/d")));
          return SetProject(absl::StrCat(parent, "/d"), kProject);
        });
    ExpectMove("older_file", EXDEV, MakeOlderFile);
    ExpectMove("parents_alone", EXDEV,
               [](const std::string &parent) -> absl::Status {
                 RETURN_IF_ERROR(Mkdir(absl::StrCat(parent, "/d")));
                 return SetProject(parent, kProject);
               });
  }

  // The directories got their project when the file was there.
  static absl::Status MakeOlderFile(const std::string &parent) {
    std::string d = absl::StrCat(parent, "/d");
    RETURN_IF_ERROR(Mkdir(d));
    RETURN_IF_ERROR(WriteFile(absl::StrCat(d, "/f")));
    RETURN_IF_ERROR(SetProject(parent, kProject));
    return SetProject(d, kProject);
  }

  // The client cannot remove an open file that is of another project than its
  // directory: its own rename to a .nfs name is refused like any other.
  static void ExpectAnOpenFileStays() {
    ASSERT_THAT(Mkdir(absl::StrCat(Server(), "/stays")), IsOk());
    ASSERT_THAT(MakeOlderFile(absl::StrCat(Server(), "/stays")), IsOk());
    std::string file = absl::StrCat(Client(), "/stays/d/f");
    ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                         BackingOpenat(DirFd::Cwd(), file, O_RDONLY));
    EXPECT_EQ(StatusToErrno(BackingUnlinkat(DirFd::Cwd(), file, 0)), EXDEV);
    ASSERT_THAT(held.Close(), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), file, 0), IsOk());
  }

  static std::string Server() { return Outside(kExport); }
  static std::string Client() { return Outside(kMount); }

 private:
  static constexpr int kFsid = 100;
  static constexpr std::string_view kExport = "/disk";
  static constexpr std::string_view kMount = "/nfs/parent";

  // Suite-wide state, never destroyed: the process ends with the guest.
  static absl::Status &SuiteStatus() {
    static absl::NoDestructor<absl::Status> status(absl::OkStatus());
    return *status;
  }
  static std::unique_ptr<NfsStack> &StackPointer() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }

  bool disk_mounted_ = false;
  bool client_mounted_ = false;
};

// fs/btrfs/inode.c:btrfs_rename and btrfs_link: the parents are of two roots.
TEST_F(NfsParentTest, NoFileLeavesABtrfsSubvolume) {
  ASSERT_NO_FATAL_FAILURE(ServeDevice("/dev/dcfs-scsi/sdb", "btrfs"));
  ExpectMove("p", EXDEV, [](const std::string &parent) {
    return MakeSubvolume(parent, "d");
  });
  // The client has no mount of its own there, by which one could tell: the
  // subvolume is of the parent's device.
  ASSERT_OK_AND_ASSIGN(
      struct statx parent_stx,
      BackingStatx(DirFd::Cwd(), absl::StrCat(Client(), "/p_nfs"), 0,
                   STATX_BASIC_STATS));
  ASSERT_OK_AND_ASSIGN(
      struct statx d_stx,
      BackingStatx(DirFd::Cwd(), absl::StrCat(Client(), "/p_nfs/d"), 0,
                   STATX_BASIC_STATS));
  EXPECT_EQ(parent_stx.stx_dev_minor, d_stx.stx_dev_minor);
  EXPECT_EQ(d_stx.stx_attributes & STATX_ATTR_MOUNT_ROOT, 0u);
}

// fs/ext4/namei.c:ext4_rename: the new parent has FS_XFLAG_PROJINHERIT and a
// project that is not the file's (projid_eq of the two).
TEST_F(NfsParentTest, AParentThatHandsAnotherProjectDownRefusesAFileOfExt4) {
  ASSERT_NO_FATAL_FAILURE(ServeTestDisk());
  ExpectProjectsMoves();
  ExpectAnOpenFileStays();
}

// fs/xfs/xfs_inode.c:xfs_rename: the same.
TEST_F(NfsParentTest, AParentThatHandsAnotherProjectDownRefusesAFileOfXfs) {
  ASSERT_NO_FATAL_FAILURE(ServeDevice("/dev/dcfs-scsi/sdc", "xfs"));
  ExpectProjectsMoves();
  ExpectAnOpenFileStays();
}

}  // namespace
}  // namespace dcfs
