// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/cache_fs_regime.h"

#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// linux/magic.h's values as the int64_t of fstatfs's f_type.
constexpr int64_t kExt4SuperMagic = EXT4_SUPER_MAGIC;
constexpr int64_t kXfsSuperMagic = XFS_SUPER_MAGIC;
constexpr int64_t kBtrfsSuperMagic = BTRFS_SUPER_MAGIC;
constexpr int64_t kTmpfsMagic = TMPFS_MAGIC;

// What every warning says of the consequence.
constexpr std::string_view kRisk =
    "a power loss can leave a torn or stale cache database, which dcfs "
    "would then serve wrongly";

bool HasLine(std::string_view lines, std::string_view line) {
  std::vector<std::string_view> all = absl::StrSplit(lines, '\n');
  return absl::c_linear_search(all, line);
}

// The kernel's name of block device `device` (its uevent's DEVNAME), which
// ext4 names its /proc/fs/ext4 directory by (s_id). Every block device's
// uevent has it (drivers/base/core.c:dev_uevent adds DEVNAME to any device
// with a device number and a name, Linux v6.18), so a uevent without it is
// reported with the read errors.
// Pinned: Ext4OptionsFactsTest.TheOptionsFileShowsTheDataModeOfAJournal
absl::StatusOr<std::string> BlockDeviceName(dev_t device) {
  ASSIGN_OR_RETURN(std::string uevent,
                   ReadProcFile(absl::StrCat("/sys/dev/block/", major(device),
                                             ":", minor(device), "/uevent")));
  for (std::string_view line : absl::StrSplit(uevent, '\n')) {
    if (absl::ConsumePrefix(&line, "DEVNAME=")) return Ext4DeviceName(line);
  }
  return NotFoundErrorBuilder() << "no DEVNAME in the uevent of block device "
                                << major(device) << ":" << minor(device);
}

}  // namespace

std::string Ext4DeviceName(std::string_view devname) {
  return absl::StrReplaceAll(devname, {{"/", "!"}});
}

std::string FilesystemTypeName(int64_t f_type) {
  switch (f_type) {
    case FUSE_SUPER_MAGIC:
      return "fuse";
    case NFS_SUPER_MAGIC:
      return "nfs";
    case OVERLAYFS_SUPER_MAGIC:
      return "overlayfs";
    case F2FS_SUPER_MAGIC:
      return "f2fs";
    case ECRYPTFS_SUPER_MAGIC:
      return "ecryptfs";
    default:
      return absl::StrFormat("0x%x", f_type);
  }
}

std::vector<std::string> CacheFsRegimeWarnings(const CacheFsFacts &facts,
                                               std::string_view cache_db) {
  std::vector<std::string> warnings;
  if (facts.type == kXfsSuperMagic || facts.type == kBtrfsSuperMagic ||
      facts.type == kTmpfsMagic) {
    // xfs and btrfs are modelled, NOCOW files and nodatacow included
    // (formal/MC_cachefs_wal_xfs.cfg, _btrfs.cfg and _btrfs_nocow.cfg);
    // a cache on tmpfs cannot survive a crash and starts cold (russ,
    // 2026-12-17).
    return warnings;
  }
  if (facts.type == kExt4SuperMagic) {
    // /proc/fs/ext4/<device>/options shows the data mode of a journal
    // (fs/ext4/super.c:_ext4_show_options, nodefs); an ext4 without one
    // shows none (ext4_fill_super clears DATA_FLAGS), and a journal that
    // does not order data before metadata is writeback.
    // Pinned: Ext4OptionsFactsTest.TheOptionsFileShowsTheDataModeOfAJournal
    if (HasLine(facts.ext4_options, "data=writeback")) {
      warnings.push_back(absl::StrCat(
          "the cache database ", cache_db,
          " is on an ext4 mounted data=writeback, outside the cache's crash "
          "contract: ext4 may show stale blocks of a file after a crash, "
          "and recovery can then keep a commit the crash had lost; ",
          kRisk, "; mount it data=ordered or move the cache"));
    } else if (!HasLine(facts.ext4_options, "data=ordered") &&
               !HasLine(facts.ext4_options, "data=journal")) {
      warnings.push_back(absl::StrCat(
          "the cache database ", cache_db,
          " is on an ext4 with no journal, outside the cache's crash "
          "contract: it may show stale blocks of a file after a crash, and "
          "recovery can then keep a commit the crash had lost; ",
          kRisk,
          "; make a journal (tune2fs -O has_journal) or move the cache"));
    }
    return warnings;
  }
  warnings.push_back(absl::StrCat(
      "the cache database ", cache_db, " is on a filesystem of type ",
      FilesystemTypeName(facts.type),
      ", which the cache's crash contract does not cover (only ext4 with a "
      "journal that orders data, xfs and btrfs are modelled); ",
      kRisk, "; move the cache to one of those"));
  return warnings;
}

absl::StatusOr<CacheFsFacts> ReadCacheFsFacts(const FileDescriptor &database) {
  CacheFsFacts facts;
  ASSIGN_OR_RETURN(struct statfs fs, BackingFstatfs(database));
  facts.type = fs.f_type;
  if (facts.type == kExt4SuperMagic) {
    // fs/ext4/sysfs.c:ext4_register_sysfs makes /proc/fs/ext4/<s_id>, and
    // s_id is the name of the block device. Not mountinfo's data=: it shows
    // the mode only when it differs from the superblock's default, which may
    // itself be writeback (fs/ext4/super.c:_ext4_show_options), and the
    // options file shows all of them.
    // Pinned: Ext4OptionsFactsTest.TheOptionsFileShowsTheDataModeOfAJournal
    // Pinned: Ext4OptionsFactsTest.MountinfoHidesADefaultOfWriteback
    ASSIGN_OR_RETURN(struct stat st, BackingFstat(database));
    ASSIGN_OR_RETURN(std::string name, BlockDeviceName(st.st_dev));
    ASSIGN_OR_RETURN(
        facts.ext4_options,
        ReadProcFile(absl::StrCat("/proc/fs/ext4/", name, "/options")));
  }
  return facts;
}

void WarnIfOutsideCrashContract(const FileDescriptor &database,
                                std::string_view cache_db) {
  absl::StatusOr<CacheFsFacts> facts = ReadCacheFsFacts(database);
  if (!facts.ok()) {
    LOG(WARNING) << "could not tell whether the filesystem of the cache "
                    "database "
                 << cache_db
                 << " keeps the cache's crash contract: " << facts.status();
    return;
  }
  for (const std::string &warning : CacheFsRegimeWarnings(*facts, cache_db)) {
    LOG(WARNING) << warning;
  }
}

}  // namespace dcfs
