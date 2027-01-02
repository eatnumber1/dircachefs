// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_filesystem.h"

#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>  // BTRFS_FIRST_FREE_OBJECTID
#include <linux/ext4.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (fspick, fsconfig)
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/cache_fs_regime.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/subvolume.h"
#include "dcfs/xfs_generation.h"

namespace dcfs {
namespace {

// The first release with 150c174a6053 (v6.13-rc1), as major and minor.
constexpr std::pair<int, int> kSyncfsReportsStoppedExt4From = {6, 13};

// The first release with 2d86293c7075 and 5679897eb104 (both v5.17-rc3), the
// pair that makes syncfs return xfs_log_force's error.
constexpr std::pair<int, int> kSyncfsReportsStoppedXfsFrom = {5, 17};

// Magic numbers that linux/magic.h does not have (fs/bcachefs, OpenZFS), for
// FstypeName only.
constexpr int64_t kZfsMagic = 0x2FC12FC1;
constexpr int64_t kBcachefsMagic = 0xCA451A4E;

constexpr std::string_view kBtrfsXattrsOfFlags[] = {"btrfs.compression"};

constexpr XattrNames kXfsAclNames[] = {
    {.name = "system.posix_acl_access", .other = "trusted.SGI_ACL_FILE"},
    {.name = "system.posix_acl_default", .other = "trusted.SGI_ACL_DEFAULT"},
};

bool IsDigits(std::string_view text) {
  return !text.empty() && absl::c_all_of(text, absl::ascii_isdigit);
}

bool ReleaseAtLeast(std::string_view release, std::pair<int, int> from) {
  // The major and minor numbers lead, joined by a dot ("6.13.0-rc1"); the rest
  // is the patch level and the build's suffix. Only digits count: a sign, a
  // space or a '-' for the dot is not a release.
  std::string_view::size_type dot = release.find('.');
  if (dot == std::string_view::npos) return false;
  std::string_view major_text = release.substr(0, dot);
  std::string_view rest = release.substr(dot + 1);
  std::string_view minor_text =
      rest.substr(0, rest.find_first_not_of("0123456789"));
  int major = 0;
  int minor = 0;
  return IsDigits(major_text) && IsDigits(minor_text) &&
         absl::SimpleAtoi(major_text, &major) &&
         absl::SimpleAtoi(minor_text, &minor) &&
         std::pair(major, minor) >= from;
}

}  // namespace

DeviceIdentity DeviceIdentityFor(int64_t f_type) {
  switch (f_type) {
    case BTRFS_SUPER_MAGIC:
      // btrfs does not support FS_IOC_GETFSUUID at all, on
      // any kernel version -- unlike ext4 and xfs (fs/ext4/super.c,
      // fs/xfs/xfs_mount.c), no file under fs/btrfs/ calls super_set_uuid(),
      // so the kernel's generic handler (ioctl_getfsuuid() in fs/ioctl.c)
      // always returns ENOTTY for it: sb->s_uuid_len is simply never set.
      // BTRFS_IOC_FS_INFO's fsid field is the same stable filesystem UUID
      // (what `btrfs filesystem show`/blkid report), reached through a
      // btrfs-specific ioctl instead of the generic one, so it stands in for
      // FS_IOC_GETFSUUID rather than this filesystem going unsupported.
      // Pinned: FilesystemAnswersFactsTest.OnlyBtrfsHasNoGenericUuid
      return DeviceIdentity::kBtrfsFsInfo;
    case NFS_SUPER_MAGIC:
      return DeviceIdentity::kNfsType;
    default:
      return DeviceIdentity::kFsUuid;
  }
}

// fs/ext4/ext4.h:EXT4_ROOT_INO, which is not UAPI.
// Pinned: HandleBytesTest.TheRootDirectoryHasItsFilesystemsNumber
constexpr uint64_t kExt4RootIno = 2;

// The label and its NUL: fs/ext4/ext4.h:EXT4_LABEL_MAX, which is not UAPI.
// Pinned: TrimLabelFactsTest.ASetLabelIsGotAndAGetCopiesOnlyItsOwnSize
constexpr size_t kExt4LabelBytes = 16 + 1;

// The same: fs/xfs/libxfs/xfs_format.h:XFSLABEL_MAX, which is not UAPI.
// Pinned: TrimLabelFactsTest.ASetLabelIsGotAndAGetCopiesOnlyItsOwnSize
constexpr size_t kXfsLabelBytes = 12 + 1;

BackingFilesystem BackingFilesystemFor(int64_t f_type,
                                       std::string_view kernel_release) {
  BackingFilesystem fs{.identity = DeviceIdentityFor(f_type)};
  switch (f_type) {
    case BTRFS_SUPER_MAGIC:
      fs.has_casefold_directories = false;
      fs.handle_format = HandleFormat::kBtrfs;
      fs.root_ino = BTRFS_FIRST_FREE_OBJECTID;
      fs.trusted_names = TrustedNamesListedTo::kAnyone;
      fs.empty_subvolume_dir_ino = BTRFS_EMPTY_SUBVOL_DIR_OBJECTID;
      fs.subvolume_root_ino = BTRFS_FIRST_FREE_OBJECTID;
      fs.inode_answers_from_memory = true;
      fs.flushes_at_close = false;
      fs.sync_scheme = SyncScheme::kOneCommit;
      fs.disk_record = DiskRecord::kBtrfsItem;
      fs.xattrs_of_flags = kBtrfsXattrsOfFlags;
      fs.label_bytes = std::nullopt;
      fs.has_own_choices = true;
      break;
    case EXT4_SUPER_MAGIC:
      fs.handle_format = HandleFormat::kExt4;
      fs.copy_ends_at_a_signal = true;
      fs.root_ino = kExt4RootIno;
      fs.label_bytes = kExt4LabelBytes;
      fs.syncfs_fails_when_stopped =
          ReleaseAtLeast(kernel_release, kSyncfsReportsStoppedExt4From);
      fs.trusted_names = TrustedNamesListedTo::kCapSysAdmin;
      fs.inode_answers_from_memory = true;
      fs.flushes_at_close = false;
      fs.has_own_choices = true;
      break;
    case XFS_SUPER_MAGIC:
      fs.has_casefold_directories = false;
      fs.handle_format = HandleFormat::kXfs;
      fs.syncfs_fails_when_stopped =
          ReleaseAtLeast(kernel_release, kSyncfsReportsStoppedXfsFrom);
      fs.sync_scheme = SyncScheme::kEachObjectAndAsk;
      fs.disk_record = DiskRecord::kXfsBulkstat;
      fs.two_named_xattrs = kXfsAclNames;
      fs.label_bytes = kXfsLabelBytes;
      fs.trusted_names = TrustedNamesListedTo::kCapSysAdmin;
      fs.inode_answers_from_memory = true;
      fs.flushes_at_close = false;
      fs.has_own_choices = true;
      break;
    case TMPFS_MAGIC:
      fs.trusted_names = TrustedNamesListedTo::kCapSysAdmin;
      fs.inode_answers_from_memory = true;
      fs.flushes_at_close = false;
      fs.has_own_choices = true;
      break;
    case NFS_SUPER_MAGIC:
      fs.has_generations = false;
      fs.has_casefold_directories = false;
      fs.has_inode_flags = false;
      fs.derived_xattrs = "system.nfs4_";
      fs.mount_flags_rule_atime = false;
      fs.attributes_come_with_names = true;
      fs.nfs4_acls = true;
      fs.checks_the_requester = true;
      fs.refuses_direct_append = true;
      fs.passes_on_a_stale_handle = true;
      fs.removal_renames_held_files = true;
      fs.syncfs_leaves_commits = true;
      fs.exclusive_create_keeps_times = false;
      fs.has_own_choices = true;
      break;
    default:
      break;
  }
  return fs;
}

bool IsDerivedXattr(const BackingFilesystem &filesystem,
                    std::string_view name) {
  return !filesystem.derived_xattrs.empty() &&
         absl::StartsWith(name, filesystem.derived_xattrs);
}

std::optional<std::string_view> OtherNameOfXattr(
    const BackingFilesystem &filesystem, std::string_view name) {
  for (const XattrNames &names : filesystem.two_named_xattrs) {
    if (name == names.name) return names.other;
    if (name == names.other) return names.name;
  }
  return std::nullopt;
}

size_t BytesWritten(const BackingFilesystem &filesystem, unsigned int cmd,
                    std::string_view answer) {
  size_t written = answer.size();
  if (cmd == FS_IOC_GETVERSION) written = sizeof(int);
  if (cmd == FS_IOC_GETFSLABEL) {
    written = filesystem.label_bytes.value_or(answer.find('\0'));
  }
  return std::min(written, answer.size());
}

void AskHowToSync(int64_t f_type, const FileDescriptor &fd,
                  BackingFilesystem &filesystem) {
  if (f_type != EXT4_SUPER_MAGIC) return;
  // A dry run does nothing but look: ENODEV without a journal
  // (fs/ext4/ioctl.c:ext4_ioctl_checkpoint, Linux v6.12, v6.18, v7.3-rc7), and
  // ENOTTY from the ext2 driver, which shares the magic.
  // Pinned: Ext4OptionsFactsTest.ACheckpointsDryRunTellsWhetherThereIsAJournal
  // Read, not pinned: the ext2 driver, which no kernel we build has
  uint32_t flags = EXT4_IOC_CHECKPOINT_FLAG_DRY_RUN;
  absl::Status asked = BackingIoctl<EXT4_IOC_CHECKPOINT>(fd, &flags).status();
  if (CarriedErrno(asked) != ENOTTY) {
    filesystem.tells_of_failed_writes = true;
  }
  if (asked.ok()) {
    filesystem.sync_scheme = SyncScheme::kOneCommitProvedLater;
  }
}

namespace {

// How many errors the ext4 that `root` is on has counted since its last e2fsck
// (errors_count in sysfs), as the kernel writes the number.
absl::StatusOr<std::string> CountedErrors(const FileDescriptor &root) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(root));
  ASSIGN_OR_RETURN(std::string device, Ext4NameOf(st.st_dev));
  ASSIGN_OR_RETURN(
      std::string text,
      ReadProcFile(absl::StrCat("/sys/fs/ext4/", device, "/errors_count")));
  return std::string(absl::StripAsciiWhitespace(text));
}

// A remount of the superblock that changes nothing.
absl::Status RemountAsItIs(const FileDescriptor &root) {
  ASSIGN_OR_RETURN(FileDescriptor context,
                   syscalls::fspick(root, "", FSPICK_EMPTY_PATH));
  return syscalls::fsconfig(context, FSCONFIG_CMD_RECONFIGURE);
}

// What starts a journal handle, which an ext4 that has failed refuses: with EIO
// if a block could not be written to its final place or the filesystem was shut
// down, and with EROFS if its journal aborted. With another error a sound one
// may refuse it too (a directory that is immutable, no free inode), so that
// says nothing. With a journal the count of errors may still be on its way,
// which the remount waits for. While the file is open it makes no filesystem
// writable that somebody made read-only.
// Pinned: Ext4ToldFailureTest.ARemountWaitsForTheCountOfErrors
// Pinned: Ext4HeldRemountTest.NoRemountMakesItWritableAgain
absl::Status StartAHandle(const BackingFilesystem &filesystem,
                          const FileDescriptor &root) {
  ASSIGN_OR_RETURN(
      FileDescriptor held,
      BackingOpenat(root, ".", O_TMPFILE | O_RDWR, S_IRUSR | S_IWUSR));
  if (filesystem.sync_scheme != SyncScheme::kOneCommitProvedLater) {
    return absl::OkStatus();
  }
  return RemountAsItIs(root);
}

}  // namespace

absl::Status AskForFailedWrites(const BackingFilesystem &filesystem,
                                const FileDescriptor &root, bool writable) {
  absl::Status started =
      writable ? StartAHandle(filesystem, root) : absl::OkStatus();
  int error = CarriedErrno(started);
  if (error == EIO || error == EROFS) {
    return DataLossErrorBuilder() << "it takes no change: " << started;
  }
  ASSIGN_OR_RETURN(std::string errors, CountedErrors(root));
  if (errors == "0") return started;
  return DataLossErrorBuilder()
         << "it has counted " << errors << " errors since its last e2fsck";
}

namespace {

// The item of the inode `ino` in the tree of `root`'s subvolume.
absl::StatusOr<struct btrfs_inode_item> BtrfsItemOf(const FileDescriptor &root,
                                                    uint64_t ino) {
  struct btrfs_ioctl_search_args args = {};
  args.key.min_objectid = ino;
  args.key.max_objectid = ino;
  args.key.min_type = BTRFS_INODE_ITEM_KEY;
  args.key.max_type = BTRFS_INODE_ITEM_KEY;
  args.key.max_offset = UINT64_MAX;
  args.key.max_transid = UINT64_MAX;
  args.key.nr_items = 1;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_TREE_SEARCH>(root, &args).status());
  if (args.key.nr_items != 1) return NotFoundErrorBuilder() << "no inode item";
  std::array<char, sizeof(struct btrfs_inode_item)> bytes = {};
  std::ranges::copy(
      std::span(args.buf)
          .subspan<sizeof(struct btrfs_ioctl_search_header), sizeof(bytes)>(),
      bytes.begin());
  return std::bit_cast<struct btrfs_inode_item>(bytes);
}

bool IsTime(const struct btrfs_timespec &on_disk,
            const struct statx_timestamp &shown) {
  return static_cast<int64_t>(le64toh(on_disk.sec)) == shown.tv_sec &&
         le32toh(on_disk.nsec) == shown.tv_nsec;
}

}  // namespace

absl::StatusOr<StatOnDisk> AskTheDisk(const BackingFilesystem &filesystem,
                                      const FileDescriptor &root,
                                      const struct statx &shown) {
  bool same = false;
  if (filesystem.disk_record == DiskRecord::kXfsBulkstat) {
    ASSIGN_OR_RETURN(uint64_t size, XfsSizeOnDisk(root, shown.stx_ino));
    same = size == shown.stx_size;
  } else {
    ASSIGN_OR_RETURN(struct btrfs_inode_item item,
                     BtrfsItemOf(root, shown.stx_ino));
    same = le64toh(item.size) == shown.stx_size &&
           IsTime(item.mtime, shown.stx_mtime) &&
           IsTime(item.ctime, shown.stx_ctime);
  }
  return same ? StatOnDisk::kNotKnownToDiffer : StatOnDisk::kDiffers;
}

std::string GenericWayWarning(int64_t f_type) {
  return absl::StrCat(
      "the source is on a filesystem of type ", FstypeName(f_type),
      ", which dcfs has no choices of its own for and no tests on: it is "
      "served the generic way, which works on any filesystem with a UUID and "
      "file handles. A failure to write that the filesystem does not report to "
      "fsync cannot "
      "be seen, and after a power loss the cache may name what the disk "
      "lost");
}

std::string FstypeName(int64_t f_type) {
  switch (f_type) {
    case EXT4_SUPER_MAGIC:
      return "ext2/3/4";
    case XFS_SUPER_MAGIC:
      return "xfs";
    case BTRFS_SUPER_MAGIC:
      return "btrfs";
    case TMPFS_MAGIC:
      return "tmpfs";
    case kZfsMagic:
      return "zfs";
    case NFS_SUPER_MAGIC:
      return "nfs";
    case FUSE_SUPER_MAGIC:
      return "fuse";
    case OVERLAYFS_SUPER_MAGIC:
      return "overlayfs";
    case PROC_SUPER_MAGIC:
      return "proc";
    case SYSFS_MAGIC:
      return "sysfs";
    case RAMFS_MAGIC:
      return "ramfs";
    case MSDOS_SUPER_MAGIC:
      return "vfat";
    case EXFAT_SUPER_MAGIC:
      return "exfat";
    case F2FS_SUPER_MAGIC:
      return "f2fs";
    case kBcachefsMagic:
      return "bcachefs";
    default:
      return absl::StrFormat("fstype 0x%x", static_cast<uint64_t>(f_type));
  }
}

absl::StatusOr<BtrfsIdentity> GetBtrfsIdentity(const FileDescriptor &fd) {
  BtrfsIdentity identity;
  struct btrfs_ioctl_fs_info_args fs_info{};
  RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_FS_INFO>(fd, &fs_info))
      << "BTRFS_IOC_FS_INFO";
  static_assert(sizeof(fs_info.fsid) == kUuidBytes);
  absl::c_copy(fs_info.fsid, identity.fsid.begin());

  struct btrfs_ioctl_get_subvol_info_args args{};
  RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args))
      << "BTRFS_IOC_GET_SUBVOL_INFO";
  identity.tree_id = args.treeid;
  identity.subvolume_read_only = (args.flags & BTRFS_ROOT_SUBVOL_RDONLY) != 0;
  return identity;
}

absl::StatusOr<SubvolumeInfo> GetSubvolumeInfo(const FileDescriptor &fd) {
  struct btrfs_ioctl_get_subvol_info_args args{};
  RETURN_IF_ERROR(IoctlAllowingOPath<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args))
      << "BTRFS_IOC_GET_SUBVOL_INFO";
  SubvolumeInfo info{.tree_id = args.treeid};
  static_assert(sizeof(args.uuid) == std::tuple_size_v<decltype(info.uuid)>);
  absl::c_copy(args.uuid, info.uuid.begin());
  return info;
}

FileHandle SubvolumeRootHandle(uint64_t tree_id) {
  // Pinned: SubvolFactsTest.ASubvolumeRootsHandleIsInode256OfItsTree
  return MakeBtrfsHandle(
      {.ino = BTRFS_FIRST_FREE_OBJECTID, .generation = 0, .tree_id = tree_id});
}

absl::StatusOr<uint64_t> StartFilesystemCommit(const FileDescriptor &fd) {
  uint64_t transaction = 0;
  RETURN_IF_ERROR(
      BackingIoctl<BTRFS_IOC_START_SYNC>(fd, &transaction).status());
  return transaction;
}

absl::Status WaitFilesystemCommit(const FileDescriptor &fd,
                                  uint64_t transaction) {
  return BackingIoctl<BTRFS_IOC_WAIT_SYNC>(fd, &transaction).status();
}

}  // namespace dcfs
