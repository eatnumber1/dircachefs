// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether the cache database's filesystem keeps the crash contract the
// cache's recovery rests on (formal/cachefs_wal.tla, CrashSound;
// formal/README.md, "The cache filesystem's WAL"). It holds on xfs, on btrfs
// (NOCOW too) and on ext4 with a journal that orders data before
// metadata (data=ordered or data=journal); it does not hold on ext4
// mounted data=writeback or without a journal
// (formal/limitations/cachefs_wal_ext4_writeback.cfg and _ext4_nojournal.cfg).
// No other filesystem is modelled. A start outside the contract logs a
// WARNING and goes on (russ, 2026-12-16, row F1564: "Warn and start";
// 2026-12-17: "Warn, except tmpfs").
#ifndef DCFS_CACHE_FS_REGIME_H_
#define DCFS_CACHE_FS_REGIME_H_

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// What is known of the cache database's filesystem. Only the fields of its
// own type are filled.
struct CacheFsFacts {
  int64_t type = 0;  // fstatfs's f_type
  // ext4: /proc/fs/ext4/<device>/options, which lists every option, the
  // defaults too ("rw\n...\ndata=ordered\n...").
  std::string ext4_options = {};
};

// One line per way `facts` is outside the contract, each naming the
// database `cache_db`, the risk and the fix. Empty when it is inside.
std::vector<std::string> CacheFsRegimeWarnings(const CacheFsFacts &facts,
                                               std::string_view cache_db);

// The name of /proc/fs/ext4's directory for the block device a uevent calls
// `devname`: ext4 names it by the device's own name (s_id, "%pg",
// fs/super.c:setup_bdev_super), in which a disk like cciss/c0d0 is
// "cciss!c0d0", while the uevent shows it with "/"
// (drivers/base/core.c:device_get_devnode, Linux v6.18).
// Read, not pinned: only some hardware's drivers name a disk with a slash
std::string Ext4DeviceName(std::string_view devname);

// The name of the ext4 on block device `device` in /proc/fs/ext4 and
// /sys/fs/ext4 (s_id): Ext4DeviceName of the device's uevent. Every block
// device's uevent has a DEVNAME (drivers/base/core.c:dev_uevent adds it to any
// device with a device number and a name, Linux v6.18), so one without it is
// an error, as a failed read is.
// Pinned: Ext4OptionsFactsTest.TheOptionsFileShowsTheDataModeOfAJournal
absl::StatusOr<std::string> Ext4NameOf(dev_t device);

// The name of the filesystem type `f_type` where this file knows it
// ("fuse", "nfs"), else "0x" and its hex digits.
std::string FilesystemTypeName(int64_t f_type);

// Reads the facts of the filesystem that holds the cache database, from
// `database`, the database file, held open. Only the cache disk's metadata,
// procfs and sysfs are read, never the backing pool.
absl::StatusOr<CacheFsFacts> ReadCacheFsFacts(const FileDescriptor &database);

// ReadCacheFsFacts, then a WARNING per CacheFsRegimeWarnings line, naming
// `cache_db` (the database's path, as the administrator gave it); a WARNING
// that the check could not run if the facts could not be read.
void WarnIfOutsideCrashContract(const FileDescriptor &database,
                                std::string_view cache_db);

}  // namespace dcfs

#endif  // DCFS_CACHE_FS_REGIME_H_
