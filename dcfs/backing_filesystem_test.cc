// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing_filesystem.h"

#include <linux/fs.h>
#include <linux/magic.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "bedrock/span_of.h"
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

// A snapshot's placeholder of a nested subvolume has inode 2.
constexpr uint64_t kEmptySubvolumeDirIno = 2;

constexpr std::string_view kNewKernel = "6.18.58-0-virt";
constexpr std::string_view kReleases[] = {kNewKernel, "7.0.0", "5.0.0", ""};

// Every question BackingFilesystem asks has a generic answer, and a file
// system dcfs has never heard of gets it, on any kernel. The structured
// binding names every member: a question added without a line here does not
// compile.
TEST(BackingFilesystemTest, AFileSystemNotNamedGetsTheGenericAnswers) {
  for (int64_t f_type :
       {int64_t{0}, int64_t{-1}, int64_t{0x12345678}, int64_t{F2FS_SUPER_MAGIC},
        int64_t{TMPFS_MAGIC}, int64_t{PROC_SUPER_MAGIC}}) {
    for (std::string_view release : kReleases) {
      auto [identity, syncfs_fails_when_stopped, trusted_names,
            empty_subvolume_dir_ino, subvolume_root_ino,
            inode_answers_from_memory, flushes_at_close, has_inode_flags,
            has_casefold_directories, has_generations, derived_xattrs,
            two_named_xattrs, xattrs_of_flags, label_bytes,
            mount_flags_rule_atime, attributes_come_with_names,
            removal_renames_held_files, nfs4_acls, checks_the_requester,
            refuses_direct_append, passes_on_a_stale_handle, sync_scheme,
            syncfs_leaves_commits, name_brings_object, tells_of_failed_writes,
            handle_format, root_ino, exclusive_create_keeps_times,
            copy_ends_at_a_signal, has_own_choices] =
          BackingFilesystemFor(f_type, release);
      EXPECT_EQ(identity, DeviceIdentity::kFsUuid) << f_type;
      EXPECT_FALSE(handle_format.has_value()) << f_type;
      EXPECT_FALSE(root_ino.has_value()) << f_type;
      EXPECT_FALSE(syncfs_fails_when_stopped) << f_type << " " << release;
      EXPECT_EQ(trusted_names, f_type == TMPFS_MAGIC
                                   ? TrustedNamesListedTo::kCapSysAdmin
                                   : TrustedNamesListedTo::kUnknown)
          << f_type;
      EXPECT_FALSE(empty_subvolume_dir_ino.has_value()) << f_type;
      EXPECT_FALSE(subvolume_root_ino.has_value()) << f_type;
      EXPECT_EQ(inode_answers_from_memory, f_type == TMPFS_MAGIC) << f_type;
      EXPECT_EQ(flushes_at_close, f_type != TMPFS_MAGIC) << f_type;
      EXPECT_TRUE(has_inode_flags) << f_type;
      EXPECT_TRUE(has_casefold_directories) << f_type;
      EXPECT_TRUE(has_generations) << f_type;
      EXPECT_EQ(derived_xattrs, "") << f_type;
      EXPECT_TRUE(two_named_xattrs.empty()) << f_type;
      EXPECT_TRUE(xattrs_of_flags.empty()) << f_type;
      EXPECT_EQ(label_bytes, FSLABEL_MAX) << f_type;
      EXPECT_TRUE(mount_flags_rule_atime) << f_type;
      EXPECT_FALSE(attributes_come_with_names) << f_type;
      EXPECT_FALSE(nfs4_acls) << f_type;
      EXPECT_FALSE(checks_the_requester) << f_type;
      EXPECT_FALSE(refuses_direct_append) << f_type;
      EXPECT_FALSE(passes_on_a_stale_handle) << f_type;
      EXPECT_FALSE(removal_renames_held_files) << f_type;
      EXPECT_FALSE(syncfs_leaves_commits) << f_type;
      EXPECT_FALSE(name_brings_object) << f_type;
      EXPECT_TRUE(exclusive_create_keeps_times) << f_type;
      EXPECT_FALSE(copy_ends_at_a_signal) << f_type;
      EXPECT_EQ(sync_scheme, SyncScheme::kEachObject) << f_type;
      EXPECT_FALSE(tells_of_failed_writes) << f_type;
      EXPECT_EQ(has_own_choices, f_type == TMPFS_MAGIC) << f_type;
    }
  }
}

TEST(BackingFilesystemTest, TheDefaultsAreTheGenericAnswers) {
  BackingFilesystem generic;
  EXPECT_EQ(generic.identity, DeviceIdentity::kFsUuid);
  EXPECT_FALSE(generic.syncfs_fails_when_stopped);
  EXPECT_EQ(generic.trusted_names, TrustedNamesListedTo::kUnknown);
  EXPECT_FALSE(generic.empty_subvolume_dir_ino.has_value());
  EXPECT_FALSE(generic.subvolume_root_ino.has_value());
  EXPECT_FALSE(generic.inode_answers_from_memory);
  EXPECT_TRUE(generic.flushes_at_close);
  EXPECT_TRUE(generic.has_inode_flags);
  EXPECT_TRUE(generic.has_generations);
  EXPECT_EQ(generic.derived_xattrs, "");
  EXPECT_TRUE(generic.mount_flags_rule_atime);
  EXPECT_FALSE(generic.attributes_come_with_names);
  EXPECT_FALSE(generic.nfs4_acls);
  EXPECT_FALSE(generic.checks_the_requester);
  EXPECT_FALSE(generic.refuses_direct_append);
  EXPECT_FALSE(generic.passes_on_a_stale_handle);
  EXPECT_FALSE(generic.removal_renames_held_files);
  EXPECT_FALSE(generic.syncfs_leaves_commits);
  EXPECT_FALSE(generic.name_brings_object);
  EXPECT_TRUE(generic.exclusive_create_keeps_times);
  EXPECT_FALSE(generic.copy_ends_at_a_signal);
  EXPECT_EQ(generic.sync_scheme, SyncScheme::kEachObject);
  EXPECT_FALSE(generic.has_own_choices);
}

TEST(BackingFilesystemTest, EachTypeIsSyncedItsOwnWay) {
  EXPECT_EQ(BackingFilesystemFor(XFS_SUPER_MAGIC, kNewKernel).sync_scheme,
            SyncScheme::kEachObjectAndAsk);
  EXPECT_TRUE(
      BackingFilesystemFor(XFS_SUPER_MAGIC, kNewKernel).name_brings_object);
  EXPECT_FALSE(
      BackingFilesystemFor(EXT4_SUPER_MAGIC, kNewKernel).name_brings_object);
  EXPECT_EQ(BackingFilesystemFor(BTRFS_SUPER_MAGIC, kNewKernel).sync_scheme,
            SyncScheme::kOneCommit);
}

// A type has choices of its own, and is not served the generic way, exactly
// when one answer above differs from the generic one: ext4, xfs, btrfs, NFS and
// tmpfs (whom its trusted.* names are listed to).
TEST(BackingFilesystemTest, OnlyTheTypesWithAnAnswerOfTheirOwnAreNamed) {
  for (std::string_view release : kReleases) {
    for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC},
                           int64_t{BTRFS_SUPER_MAGIC}, int64_t{TMPFS_MAGIC}}) {
      BackingFilesystem fs = BackingFilesystemFor(f_type, release);
      EXPECT_TRUE(fs.has_own_choices) << f_type;
      EXPECT_TRUE(fs.inode_answers_from_memory) << f_type;
    }
    for (int64_t f_type :
         {int64_t{F2FS_SUPER_MAGIC}, int64_t{0}, int64_t{0x12345678}}) {
      EXPECT_FALSE(BackingFilesystemFor(f_type, release).has_own_choices)
          << f_type;
    }
  }
}

// The line the start logs for a source served the generic way says which type
// it is, that dcfs has no tests on it, and what it then cannot see.
TEST(BackingFilesystemTest, TheGenericWayWarningNamesTheTypeTheTestsAndTheGap) {
  std::string warning = GenericWayWarning(F2FS_SUPER_MAGIC);
  EXPECT_THAT(warning, HasSubstr("f2fs"));
  EXPECT_THAT(warning, HasSubstr("no tests"));
  EXPECT_THAT(warning, HasSubstr("does not report"));
  EXPECT_THAT(GenericWayWarning(0x12345678), HasSubstr("0x12345678"));
}

// Ext4's syncfs reports a stopped file system from 150c174a6053 (v6.13-rc1),
// where 6.12's returns 0. The release is uname(2)'s.
TEST(BackingFilesystemTest, ExtFourSyncfsReportsAStopFromLinux6Point13) {
  for (std::string_view release :
       {"6.12.114-0-virt", "6.12.0", "6.1.0", "5.15.0-91-generic"}) {
    EXPECT_FALSE(BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
                     .syncfs_fails_when_stopped)
        << release;
  }
  for (std::string_view release : {"6.13.0-rc1", "6.13.0", "6.18.58-0-virt",
                                   "6.100.0", "7.0.0", "7.3.0-rc7"}) {
    EXPECT_TRUE(BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
                    .syncfs_fails_when_stopped)
        << release;
  }
}

// Xfs's, from 2d86293c7075 and 5679897eb104 (both v5.17-rc3), well below the
// floor's 6.12.
TEST(BackingFilesystemTest, XfsSyncfsReportsAStopFromLinux5Point17) {
  for (std::string_view release : {"5.16.20", "4.19.0"}) {
    EXPECT_FALSE(BackingFilesystemFor(XFS_SUPER_MAGIC, release)
                     .syncfs_fails_when_stopped)
        << release;
  }
  for (std::string_view release : {"5.17.0-rc3", "5.17.0", "6.12.114-0-virt",
                                   "6.18.58-0-virt", "7.3.0-rc7"}) {
    EXPECT_TRUE(BackingFilesystemFor(XFS_SUPER_MAGIC, release)
                    .syncfs_fails_when_stopped)
        << release;
  }
}

// What does not start with a major and a minor number is not known to have the
// change, so a sync point keeps its fsync.
TEST(BackingFilesystemTest, NotAReleaseIsNotKnownToHaveTheChange) {
  for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC}}) {
    for (std::string_view release :
         {"", "7", "7.", ".13", "x.13", "6.x", "7-rc1", "seven.0", "7-0",
          "6-13", "+7.0", " 7.0", "7.+0", "7. 0", "-7.0", "not a release",
          // Only digits, but more than an int holds.
          "99999999999.1", "6.99999999999"}) {
      EXPECT_FALSE(
          BackingFilesystemFor(f_type, release).syncfs_fails_when_stopped)
          << f_type << " " << release;
    }
  }
}

// Btrfs has no FS_IOC_GETFSUUID (no file under fs/btrfs/ calls
// super_set_uuid()), so its identity is its own ioctls'.
TEST(BackingFilesystemTest, BtrfsHasItsOwnIdentity) {
  BackingFilesystem btrfs = BackingFilesystemFor(BTRFS_SUPER_MAGIC, kNewKernel);
  EXPECT_EQ(btrfs.identity, DeviceIdentity::kBtrfsFsInfo);
  for (std::string_view release : kReleases) {
    EXPECT_FALSE(BackingFilesystemFor(BTRFS_SUPER_MAGIC, release)
                     .syncfs_fails_when_stopped)
        << release;
  }
  EXPECT_EQ(BackingFilesystemFor(EXT4_SUPER_MAGIC, kNewKernel).identity,
            DeviceIdentity::kFsUuid);
  EXPECT_EQ(BackingFilesystemFor(XFS_SUPER_MAGIC, kNewKernel).identity,
            DeviceIdentity::kFsUuid);
}

TEST(BackingFilesystemTest, BtrfsAloneKeepsAFlagAsAnXattr) {
  EXPECT_THAT(
      BackingFilesystemFor(BTRFS_SUPER_MAGIC, kNewKernel).xattrs_of_flags,
      ElementsAre("btrfs.compression"));
  for (int64_t f_type : {EXT4_SUPER_MAGIC, XFS_SUPER_MAGIC}) {
    EXPECT_TRUE(
        BackingFilesystemFor(f_type, kNewKernel).xattrs_of_flags.empty());
  }
}

TEST(BackingFilesystemTest, XfsAloneHasTwoNamesOfAnAcl) {
  BackingFilesystem xfs = BackingFilesystemFor(XFS_SUPER_MAGIC, kNewKernel);
  EXPECT_EQ(OtherNameOfXattr(xfs, "system.posix_acl_access"),
            "trusted.SGI_ACL_FILE");
  EXPECT_EQ(OtherNameOfXattr(xfs, "trusted.SGI_ACL_DEFAULT"),
            "system.posix_acl_default");
  EXPECT_EQ(OtherNameOfXattr(xfs, "user.a"), std::nullopt);
  for (int64_t f_type :
       {int64_t{EXT4_SUPER_MAGIC}, int64_t{BTRFS_SUPER_MAGIC}}) {
    EXPECT_EQ(OtherNameOfXattr(BackingFilesystemFor(f_type, kNewKernel),
                               "system.posix_acl_access"),
              std::nullopt);
  }
}

// An NFS client says only its type; it has no generations, its ACLs
// are the server's to make, and so are the access times. The rest of its
// answers are the generic ones, on any kernel. The structured binding names
// every member, as above.
TEST(BackingFilesystemTest, NfsHasOnlyItsTypeForAnIdentity) {
  for (std::string_view release : kReleases) {
    auto [identity, syncfs_fails_when_stopped, trusted_names,
          empty_subvolume_dir_ino, subvolume_root_ino,
          inode_answers_from_memory, flushes_at_close, has_inode_flags,
          has_casefold_directories, has_generations, derived_xattrs,
          two_named_xattrs, xattrs_of_flags, label_bytes,
          mount_flags_rule_atime, attributes_come_with_names,
          removal_renames_held_files, nfs4_acls, checks_the_requester,
          refuses_direct_append, passes_on_a_stale_handle, sync_scheme,
          syncfs_leaves_commits, name_brings_object, tells_of_failed_writes,
          handle_format, root_ino, exclusive_create_keeps_times,
          copy_ends_at_a_signal, has_own_choices] =
        BackingFilesystemFor(NFS_SUPER_MAGIC, release);
    EXPECT_EQ(identity, DeviceIdentity::kNfsType);
    EXPECT_FALSE(handle_format.has_value());
    EXPECT_FALSE(root_ino.has_value());
    EXPECT_FALSE(syncfs_fails_when_stopped) << release;
    EXPECT_EQ(trusted_names, TrustedNamesListedTo::kUnknown);
    EXPECT_FALSE(empty_subvolume_dir_ino.has_value());
    EXPECT_FALSE(subvolume_root_ino.has_value());
    // dcfs's stop asks nothing of a server, which may be away.
    EXPECT_FALSE(inode_answers_from_memory);
    EXPECT_TRUE(flushes_at_close);
    EXPECT_FALSE(has_inode_flags);
    EXPECT_FALSE(has_casefold_directories);
    EXPECT_FALSE(has_generations);
    EXPECT_EQ(derived_xattrs, "system.nfs4_");
    EXPECT_TRUE(two_named_xattrs.empty());
    EXPECT_TRUE(xattrs_of_flags.empty());
    EXPECT_EQ(label_bytes, FSLABEL_MAX);
    EXPECT_FALSE(mount_flags_rule_atime);
    EXPECT_TRUE(attributes_come_with_names);
    EXPECT_TRUE(nfs4_acls);
    EXPECT_TRUE(checks_the_requester);
    EXPECT_TRUE(refuses_direct_append);
    EXPECT_TRUE(passes_on_a_stale_handle);
    EXPECT_TRUE(removal_renames_held_files);
    EXPECT_TRUE(syncfs_leaves_commits);
    EXPECT_TRUE(name_brings_object);
    EXPECT_FALSE(exclusive_create_keeps_times);
    EXPECT_FALSE(copy_ends_at_a_signal);
    EXPECT_EQ(sync_scheme, SyncScheme::kEachObject);
    EXPECT_FALSE(tells_of_failed_writes);
    EXPECT_TRUE(has_own_choices);
  }
}

// Only a type that cannot have a case-insensitive directory is not asked for
// the flag of one.
TEST(BackingFilesystemTest, XfsAndBtrfsHaveNoCaseInsensitiveDirectories) {
  for (std::string_view release : kReleases) {
    for (int64_t f_type :
         {int64_t{XFS_SUPER_MAGIC}, int64_t{BTRFS_SUPER_MAGIC}}) {
      EXPECT_FALSE(
          BackingFilesystemFor(f_type, release).has_casefold_directories)
          << f_type;
    }
    EXPECT_TRUE(BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
                    .has_casefold_directories);
  }
}

// Whom listxattr lists trusted.* names (the sources are in the header's enum):
// btrfs lists them to anyone, ext4, xfs and tmpfs to CAP_SYS_ADMIN, and
// any other is not known.
TEST(BackingFilesystemTest, TrustedNamesAreListedAsTheTypeDecides) {
  for (std::string_view release : kReleases) {
    EXPECT_EQ(BackingFilesystemFor(BTRFS_SUPER_MAGIC, release).trusted_names,
              TrustedNamesListedTo::kAnyone);
    for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC},
                           int64_t{TMPFS_MAGIC}}) {
      EXPECT_EQ(BackingFilesystemFor(f_type, release).trusted_names,
                TrustedNamesListedTo::kCapSysAdmin)
          << f_type;
    }
  }
}

// A btrfs snapshot stands an empty directory of inode 2 in for a nested
// subvolume, and no other type has such a directory.
TEST(BackingFilesystemTest, OnlyBtrfsHasAnEmptySubvolumePlaceholder) {
  for (std::string_view release : kReleases) {
    EXPECT_EQ(BackingFilesystemFor(BTRFS_SUPER_MAGIC, release)
                  .empty_subvolume_dir_ino,
              std::optional<uint64_t>(kEmptySubvolumeDirIno));
    for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC},
                           int64_t{TMPFS_MAGIC}, int64_t{F2FS_SUPER_MAGIC}}) {
      EXPECT_FALSE(BackingFilesystemFor(f_type, release)
                       .empty_subvolume_dir_ino.has_value())
          << f_type;
    }
  }
}

// The root of a btrfs subvolume is told by its inode number, 256, and no other
// type has subvolumes.
TEST(BackingFilesystemTest, OnlyBtrfsHasASubvolumeRootInode) {
  for (std::string_view release : kReleases) {
    EXPECT_EQ(
        BackingFilesystemFor(BTRFS_SUPER_MAGIC, release).subvolume_root_ino,
        std::optional<uint64_t>(256));
    for (int64_t f_type : {int64_t{EXT4_SUPER_MAGIC}, int64_t{XFS_SUPER_MAGIC},
                           int64_t{TMPFS_MAGIC}, int64_t{F2FS_SUPER_MAGIC}}) {
      EXPECT_FALSE(
          BackingFilesystemFor(f_type, release).subvolume_root_ino.has_value())
          << f_type;
    }
  }
}

// The btrfs handle of a subvolume's root directory
// (kernel_facts_btrfs_subvol_test's B4): handle type 0x4d, then the objectid
// 256, the tree id (both native order) and a generation of 0.
TEST(BackingFilesystemTest, TheSubvolumeRootHandleIsABtrfsHandleOfObjectid256) {
  constexpr int kFileidBtrfsWithoutParent = 0x4d;
  constexpr uint64_t kFirstFreeObjectid = 256;
  constexpr uint64_t kTree = 0x0102030405060708;
  FileHandle handle = SubvolumeRootHandle(kTree);
  EXPECT_EQ(handle.handle_type, kFileidBtrfsWithoutParent);
  ASSERT_EQ(handle.bytes.size(), (2 * sizeof(uint64_t)) + sizeof(uint32_t));
  std::string bytes(handle.bytes.begin(), handle.bytes.end());
  std::span<const char> view(bytes);
  uint64_t objectid = Load<uint64_t>(view);
  uint64_t tree = Load<uint64_t>(view.subspan(sizeof(objectid)));
  uint32_t generation =
      Load<uint32_t>(view.subspan(sizeof(objectid) + sizeof(tree)));
  EXPECT_EQ(objectid, kFirstFreeObjectid);
  EXPECT_EQ(tree, kTree);
  EXPECT_EQ(generation, 0u);
}

TEST(BackingFilesystemTest, FstypeNameKnown) {
  EXPECT_EQ(FstypeName(0xEF53), "ext2/3/4");
  EXPECT_EQ(FstypeName(0x58465342), "xfs");
  EXPECT_EQ(FstypeName(0x9123683E), "btrfs");
  EXPECT_EQ(FstypeName(0x01021994), "tmpfs");
  EXPECT_EQ(FstypeName(0x2FC12FC1), "zfs");
  EXPECT_EQ(FstypeName(0x6969), "nfs");
  EXPECT_EQ(FstypeName(0x65735546), "fuse");
  EXPECT_EQ(FstypeName(0x794C7630), "overlayfs");
  EXPECT_EQ(FstypeName(0x9FA0), "proc");
  EXPECT_EQ(FstypeName(0x62656572), "sysfs");
  EXPECT_EQ(FstypeName(0x858458F6), "ramfs");
  EXPECT_EQ(FstypeName(0x4D44), "vfat");
  EXPECT_EQ(FstypeName(0x2011BAB0), "exfat");
  EXPECT_EQ(FstypeName(0xF2F52010), "f2fs");
  EXPECT_EQ(FstypeName(0xCA451A4E), "bcachefs");
}

TEST(BackingFilesystemTest, FstypeNameUnknown) {
  EXPECT_THAT(FstypeName(0x12345678), HasSubstr("0x12345678"));
}

}  // namespace
}  // namespace dcfs
