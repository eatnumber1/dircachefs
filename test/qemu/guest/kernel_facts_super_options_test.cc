// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel shows of a mounted filesystem's own options and state, where
// dcfs reads it: the layers of an overlayfs (dcfs/mounts_below.cc), and an
// ext4's data mode and whether it has a journal (dcfs/cache_fs_regime.cc,
// dcfs/backing_filesystem.cc). No dcfs. Read at Linux v6.12, v6.18 and
// v7.3-rc7, and run on each.
//
// vdb, the test's directory, is an ext4 with a journal, sda another, sdb one
// without, and sdc one with a journal and no checksum of its superblock.

#include <fcntl.h>
#include <linux/ext4.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The super options of the mount at `mountpoint`, the last field of its
// mountinfo line, that start with one of `names`.
absl::StatusOr<std::vector<std::string>> SuperOptions(
    std::string_view mountpoint, const std::vector<std::string_view> &names) {
  constexpr size_t kMountPoint = 4;
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kMountPoint || fields[kMountPoint] != mountpoint) {
      continue;
    }
    std::vector<std::string> found;
    for (std::string_view option : absl::StrSplit(fields.back(), ',')) {
      if (absl::c_any_of(names, [&](std::string_view name) {
            return absl::StartsWith(option, name);
          })) {
        found.emplace_back(option);
      }
    }
    return found;
  }
  return NotFoundErrorBuilder() << mountpoint << " in " << mountinfo;
}

// The layers of an overlayfs mounted with `options`, as mountinfo shows them.
absl::StatusOr<std::vector<std::string>> LayersShown(
    std::string_view name, const std::string &options) {
  std::string mountpoint = absl::StrCat(TestTmp(), "/", name);
  RETURN_IF_ERROR(Mkdir(mountpoint));
  RETURN_IF_ERROR(
      BackingMount("overlay", mountpoint, "overlay", 0, options.c_str()));
  absl::StatusOr<std::vector<std::string>> shown =
      SuperOptions(mountpoint, {"lowerdir", "upperdir", "datadir"});
  RETURN_IF_ERROR(BackingUmount2(mountpoint, 0));
  return shown;
}

// lowerdir and upperdir are shown as their mounter wrote them, a backslash
// before a colon of a path included (fs/overlayfs/params.c:ovl_show_options),
// with the octal escapes of seq_show_option for a space and a backslash. Two
// colons come before a data layer. A lowerdir+ or a datadir+ is one path, in
// which a colon needs no backslash.
TEST(OverlayOptionsFactsTest, TheLayersAreShownAsTheirMounterWroteThem) {
  std::string in = absl::StrCat(TestTmp(), "/layers");
  ASSERT_THAT(Mkdir(in), IsOk());
  for (std::string_view name : {"/a:b", "/c d", "/up:per", "/work"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(in, name)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> joined,
      LayersShown("joined", absl::StrCat("lowerdir=", in, "/a\\:b:", in,
                                         "/c d,upperdir=", in,
                                         "/up\\:per,workdir=", in, "/work")));
  EXPECT_THAT(
      joined,
      ElementsAre(absl::StrCat("lowerdir=", in, "/a\\134:b:", in, "/c\\040d"),
                  absl::StrCat("upperdir=", in, "/up\\134:per")));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> added,
      LayersShown("added", absl::StrCat("lowerdir+=", in, "/a:b,lowerdir+=", in,
                                        "/c d")));
  EXPECT_THAT(added, ElementsAre(absl::StrCat("lowerdir+=", in, "/a:b"),
                                 absl::StrCat("lowerdir+=", in, "/c\\040d")));
  // A data layer needs metacopy (fs/overlayfs/params.c:ovl_fs_params_verify).
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> data,
      LayersShown("data", absl::StrCat("metacopy=on,lowerdir=", in,
                                       "/c d::", in, "/work")));
  EXPECT_THAT(data, ElementsAre(absl::StrCat("lowerdir=", in, "/c\\040d::", in,
                                             "/work")));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> data_added,
      LayersShown("data_added", absl::StrCat("metacopy=on,lowerdir+=", in,
                                             "/c d,datadir+=", in, "/a:b")));
  EXPECT_THAT(data_added,
              ElementsAre(absl::StrCat("lowerdir+=", in, "/c\\040d"),
                          absl::StrCat("datadir+=", in, "/a:b")));
}

// A layer can be given as a descriptor (fs/overlayfs/params.c:ovl_parse_layer;
// not in v6.12), and is shown as the kernel's path of it: a backslash of its
// name is no escape, which the text of an upperdir does not tell from one that
// is, and the root of a detached mount is "/".
TEST(OverlayOptionsFactsTest, ALayerGivenAsADescriptorIsShownAsItsPath) {
  std::string in = absl::StrCat(TestTmp(), "/described");
  for (std::string_view name : {"", "/lower", "/up\\per", "/work", "/mnt"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(in, name)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor context, syscalls::fsopen("overlay", 0));
  auto add = [&](std::string_view key, std::string_view name) -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor directory,
                     BackingOpenat(DirFd::kCwd, absl::StrCat(in, name),
                                   O_RDONLY | O_DIRECTORY));
    return FsconfigFd(context, key, directory);
  };
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  if (absl::StartsWith(uts.release, "6.12.")) {
    EXPECT_EQ(StatusToErrno(add("upperdir", "/up\\per")), EINVAL);
    return;
  }
  EXPECT_THAT(add("upperdir", "/up\\per"), IsOk());
  EXPECT_THAT(add("workdir", "/work"), IsOk());
  std::string lower = absl::StrCat(in, "/lower");
  ASSERT_THAT(BackingMount("tmpfs", lower, "tmpfs", 0, nullptr), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor detached,
      syscalls::open_tree(DirFd::kCwd, lower, OPEN_TREE_CLONE));
  EXPECT_THAT(BackingUmount2(lower, 0), IsOk());
  EXPECT_THAT(FsconfigFd(context, "lowerdir+", detached), IsOk());
  ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor mount, syscalls::fsmount(context, 0, 0));
  std::string mountpoint = absl::StrCat(in, "/mnt");
  ASSERT_THAT(syscalls::move_mount(mount, "", DirFd::kCwd, mountpoint,
                                   MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  EXPECT_THAT(
      SuperOptions(mountpoint, {"lowerdir", "upperdir"}),
      IsOkAndHolds(ElementsAre("lowerdir+=/",
                               absl::StrCat("upperdir=", in, "/up\\134per"))));
  EXPECT_THAT(BackingUmount2(mountpoint, MNT_DETACH), IsOk());
}

// A layer named by a symlink is the directory it leads to
// (fs/overlayfs/params.c:ovl_mount_dir_noesc), and is shown as the symlink.
TEST(OverlayOptionsFactsTest, ALayerIsFollowedThroughASymlink) {
  std::string in = absl::StrCat(TestTmp(), "/linked");
  for (std::string_view name : {"", "/target", "/target/below", "/other"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(in, name)), IsOk());
  }
  ASSERT_THAT(syscalls::symlink("target", absl::StrCat(in, "/link")), IsOk());
  std::string layers = absl::StrCat("lowerdir=", in, "/link:", in, "/other");
  std::string mountpoint = absl::StrCat(TestTmp(), "/followed");
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  ASSERT_THAT(BackingMount("overlay", mountpoint, "overlay", 0, layers.c_str()),
              IsOk());
  EXPECT_THAT(
      BackingFstatat(DirFd::kCwd, absl::StrCat(mountpoint, "/below")).status(),
      IsOk());
  EXPECT_THAT(SuperOptions(mountpoint, {"lowerdir"}),
              IsOkAndHolds(ElementsAre(layers)));
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
}

// A workdir on another mount than upperdir's is EINVAL, on another mount of
// the same filesystem too (fs/overlayfs/super.c:ovl_get_workdir).
TEST(OverlayOptionsFactsTest, TheWorkdirIsOnTheUpperdirsMount) {
  std::string in = absl::StrCat(TestTmp(), "/workdirs");
  ASSERT_THAT(Mkdir(in), IsOk());
  for (std::string_view name : {"/lower", "/upper", "/work", "/mnt"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(in, name)), IsOk());
  }
  std::string bound = absl::StrCat(in, "/work");
  auto mount = [&] {
    std::string options = absl::StrCat("lowerdir=", in, "/lower,upperdir=", in,
                                       "/upper,workdir=", in, "/work");
    return StatusToErrno(BackingMount("overlay", absl::StrCat(in, "/mnt"),
                                      "overlay", 0, options.c_str()));
  };
  ASSERT_THAT(BackingMount(bound.c_str(), bound, nullptr, MS_BIND, nullptr),
              IsOk());
  EXPECT_EQ(mount(), EINVAL);
  EXPECT_THAT(BackingUmount2(bound, 0), IsOk());
  EXPECT_EQ(mount(), 0);
  EXPECT_THAT(BackingUmount2(absl::StrCat(in, "/mnt"), 0), IsOk());
}

// What the kernel says of an ext4 mounted from `disk` with `options`: the
// "data=" lines of /proc/fs/ext4/NAME/options, whose NAME is the DEVNAME of the
// uevent of its device, the "data=" options of mountinfo, and the error of a
// dry run of EXT4_IOC_CHECKPOINT.
struct Ext4Says {
  std::vector<std::string> proc;
  std::vector<std::string> mountinfo;
  int checkpoint = 0;
};

absl::StatusOr<std::string> DeviceName(dev_t device) {
  ASSIGN_OR_RETURN(std::string uevent, ReadFileToString(absl::StrCat(
                                           "/sys/dev/block/", major(device),
                                           ":", minor(device), "/uevent")));
  constexpr std::string_view kKey = "DEVNAME=";
  for (std::string_view line : absl::StrSplit(uevent, '\n')) {
    if (absl::StartsWith(line, kKey)) {
      return std::string(line.substr(kKey.size()));
    }
  }
  return NotFoundErrorBuilder() << kKey << " in " << uevent;
}

absl::StatusOr<Ext4Says> AskExt4(const std::string &mountpoint) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::kCwd, mountpoint, O_RDONLY));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(root));
  ASSIGN_OR_RETURN(std::string name, DeviceName(st.st_dev));
  ASSIGN_OR_RETURN(
      std::string options,
      ReadFileToString(absl::StrCat("/proc/fs/ext4/", name, "/options")));
  Ext4Says says;
  for (std::string_view line : absl::StrSplit(options, '\n')) {
    if (absl::StartsWith(line, "data=")) says.proc.emplace_back(line);
  }
  ASSIGN_OR_RETURN(says.mountinfo, SuperOptions(mountpoint, {"data="}));
  uint32_t flags = EXT4_IOC_CHECKPOINT_FLAG_DRY_RUN;
  says.checkpoint =
      StatusToErrno(BackingIoctl<EXT4_IOC_CHECKPOINT>(root, &flags).status());
  return says;
}

absl::StatusOr<Ext4Says> MountAndAskExt4(const std::string &disk,
                                         const std::string &options) {
  std::string mountpoint = absl::StrCat(TestTmp(), "/ext4");
  if (absl::Status made = Mkdir(mountpoint);
      !made.ok() && StatusToErrno(made) != EEXIST) {
    return made;
  }
  RETURN_IF_ERROR(
      BackingMount(disk.c_str(), mountpoint, "ext4", 0, options.c_str()));
  absl::StatusOr<Ext4Says> says = AskExt4(mountpoint);
  RETURN_IF_ERROR(BackingUmount2(mountpoint, 0));
  return says;
}

// The options file shows the data mode of every ext4 with a journal
// (fs/ext4/super.c:_ext4_show_options with nodefs), mountinfo only one that is
// not the superblock's default; an ext4 without a journal shows none.
TEST(Ext4OptionsFactsTest, TheOptionsFileShowsTheDataModeOfAJournal) {
  ASSERT_OK_AND_ASSIGN(Ext4Says ordered,
                       MountAndAskExt4("/dev/dcfs-scsi/sda", ""));
  EXPECT_THAT(ordered.proc, ElementsAre("data=ordered"));
  EXPECT_THAT(ordered.mountinfo, IsEmpty());
  ASSERT_OK_AND_ASSIGN(Ext4Says writeback,
                       MountAndAskExt4("/dev/dcfs-scsi/sda", "data=writeback"));
  EXPECT_THAT(writeback.proc, ElementsAre("data=writeback"));
  EXPECT_THAT(writeback.mountinfo, ElementsAre("data=writeback"));
  ASSERT_OK_AND_ASSIGN(Ext4Says none,
                       MountAndAskExt4("/dev/dcfs-scsi/sdb", ""));
  EXPECT_THAT(none.proc, IsEmpty());
  EXPECT_THAT(none.mountinfo, IsEmpty());
}

// An ext4 whose superblock makes data=writeback the default (tune2fs -o
// journal_data_writeback; EXT4_DEFM_JMODE_WBACK, fs/ext4/ext4.h) shows it in
// the options file and not in mountinfo.
TEST(Ext4OptionsFactsTest, MountinfoHidesADefaultOfWriteback) {
  // Of the superblock, which is at 1024 bytes, and its s_default_mount_opts.
  constexpr off_t kDefaultMountOptions = 1024 + 0x100;
  constexpr uint32_t kJournalModeWriteback = 0x60;
  std::string disk = "/dev/dcfs-scsi/sdc";
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                         BackingOpenat(DirFd::kCwd, disk, O_RDWR));
    uint32_t options = 0;
    ASSERT_THAT(
        BackingPread(device, &options, sizeof(options), kDefaultMountOptions),
        IsOkAndHolds(sizeof(options)));
    options |= kJournalModeWriteback;
    ASSERT_THAT(
        BackingPwrite(device, &options, sizeof(options), kDefaultMountOptions),
        IsOkAndHolds(sizeof(options)));
  }
  ASSERT_OK_AND_ASSIGN(Ext4Says says, MountAndAskExt4(disk, ""));
  EXPECT_THAT(says.proc, ElementsAre("data=writeback"));
  EXPECT_THAT(says.mountinfo, IsEmpty());
}

// A dry run of EXT4_IOC_CHECKPOINT is ENODEV on an ext4 without a journal
// (fs/ext4/ioctl.c:ext4_ioctl_checkpoint), and answers 0 on one with.
TEST(Ext4OptionsFactsTest, ACheckpointsDryRunTellsWhetherThereIsAJournal) {
  ASSERT_OK_AND_ASSIGN(Ext4Says journal,
                       MountAndAskExt4("/dev/dcfs-scsi/sda", ""));
  EXPECT_EQ(journal.checkpoint, 0);
  ASSERT_OK_AND_ASSIGN(Ext4Says none,
                       MountAndAskExt4("/dev/dcfs-scsi/sdb", ""));
  EXPECT_EQ(none.checkpoint, ENODEV);
}

// The little-endian number at `offset` of `device`.
template <typename T>
absl::StatusOr<T> NumberAt(const FileDescriptor &device, off_t offset) {
  T number = 0;
  ASSIGN_OR_RETURN(size_t read,
                   BackingPread(device, &number, sizeof(number), offset));
  if (read != sizeof(number)) return InternalErrorBuilder() << "read " << read;
  return number;
}

// Where the root directory's inode is on an ext4 of `device`
// (Documentation/filesystems/ext4: the superblock, the first group's
// descriptor and its inode table).
absl::StatusOr<off_t> RootInodeAt(const FileDescriptor &device) {
  constexpr off_t kSuperblock = 1024;
  constexpr off_t kFirstDataBlock = kSuperblock + 0x14;
  constexpr off_t kLogBlockSize = kSuperblock + 0x18;
  constexpr off_t kInodeSize = kSuperblock + 0x58;
  constexpr off_t kInodeTable = 0x8;
  ASSIGN_OR_RETURN(uint32_t first, NumberAt<uint32_t>(device, kFirstDataBlock));
  ASSIGN_OR_RETURN(uint32_t log, NumberAt<uint32_t>(device, kLogBlockSize));
  ASSIGN_OR_RETURN(uint16_t inode, NumberAt<uint16_t>(device, kInodeSize));
  off_t block = kSuperblock << log;
  ASSIGN_OR_RETURN(
      uint32_t table,
      NumberAt<uint32_t>(device, ((off_t{first} + 1) * block) + kInodeTable));
  // Inode 2, the second of the table.
  return (off_t{table} * block) + inode;
}

// statx gives a birth time's nanoseconds as the filesystem has them: ext4
// decodes a second or more from a damaged inode
// (fs/ext4/ext4.h:ext4_decode_extra_time), and nothing refuses it
// (fs/stat.c:cp_statx).
TEST(Ext4OptionsFactsTest, ABirthTimeMayHaveASecondOfNanoseconds) {
  // The inode's i_crtime_extra: the nanoseconds, above two bits of epoch.
  constexpr off_t kBirthTimeExtra = 0x94;
  constexpr uint32_t kDamaged = 0xffffffff;
  constexpr uint32_t kEpochBits = 2;
  std::string disk = "/dev/dcfs-scsi/sdc";
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                         BackingOpenat(DirFd::kCwd, disk, O_RDWR));
    ASSERT_OK_AND_ASSIGN(off_t inode, RootInodeAt(device));
    ASSERT_THAT(BackingPwrite(device, &kDamaged, sizeof(kDamaged),
                              inode + kBirthTimeExtra),
                IsOkAndHolds(sizeof(kDamaged)));
  }
  std::string mountpoint = absl::StrCat(TestTmp(), "/birth");
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  ASSERT_THAT(BackingMount(disk.c_str(), mountpoint, "ext4", 0, nullptr),
              IsOk());
  absl::StatusOr<struct statx> stx =
      BackingStatx(DirFd::kCwd, mountpoint, 0, STATX_BTIME);
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  ASSERT_THAT(stx, IsOk());
  EXPECT_NE(stx->stx_mask & STATX_BTIME, 0u);
  EXPECT_EQ(stx->stx_btime.tv_nsec, kDamaged >> kEpochBits);
}

}  // namespace
}  // namespace dcfs
