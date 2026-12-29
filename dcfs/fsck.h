// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FSCK_H_
#define DCFS_FSCK_H_

// fsck.dcfs (plan step 15.5; russ, 2026-10-09: "add support for the sixth
// field of fstab, so you can do fsck via fstab on a filesystem that's set up
// via dcfs"). `fsck -A` and systemd's systemd-fsck@.service run
// `fsck.<type> [FLAGS] DEVICE` before they mount a line whose passno is not
// 0. It gets only the device and fsck's flags, so the helper finds its fstab
// line (`findmnt --fstab`, as a child) for dcfs's options, then:
//  1. the backing filesystem: dcfs serves a directory, so there is no device
//     to check, and it says so;
//  2. dcfs's own cache database (CheckCacheDatabase): that no daemon holds
//     it, SQLite's integrity_check, the schema version, that every flag is 0
//     or 1, and the dirty set's sanity. A cache is rebuilt, not repaired: with
//     -a, -p or -y a corrupt one is deleted and the next mount starts cold (not
//     one that could not be checked, which says nothing of it), unless an
//     earlier mount of it still lives (dcfs/held_mounts.h); with -n (or no mode
//     flag: there is nobody to ask) it is only reported.
// With --with-source, a cache that is found clean is then compared with the
// source (dcfs/fsck_source.h), which is only reported.
// The exit status is fsck(8)'s, the backing's and the cache's combined as
// fsck(8) combines them (bitwise or). No timer: a database a daemon holds is
// reported, not waited for.

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

inline constexpr std::string_view kFsckHelperName = "fsck.dcfs";
// Whether `name` (argv[0] without its directory) is fsck.dcfs.
bool IsFsckHelperName(std::string_view name);

// fsck(8)'s exit status bits.
inline constexpr int kFsckOk = 0;
inline constexpr int kFsckCorrected = 1;
inline constexpr int kFsckReboot = 2;
inline constexpr int kFsckUncorrected = 4;
inline constexpr int kFsckOperational = 8;
inline constexpr int kFsckUsage = 16;

// How fsck(8) combines the statuses of several checkers: the bits are or'ed.
int CombineFsckStatus(int a, int b);

enum class FsckMode {
  kReport,  // -n, or no mode flag: find and say, change nothing
  kRepair,  // -a, -p, -y
};

// `fsck.dcfs [-apynf] [--with-source] [-C[FD]] [-o OPTIONS] [-V] DEVICE`.
struct FsckArgs {
  std::string device;
  FsckMode mode = FsckMode::kReport;
  bool version = false;  // -V alone
  bool with_source = false;
  // `-o OPTIONS`: the dcfs options of the filesystem (what fstab's fourth
  // field says), for a check run by hand with no fstab line; fstab is not
  // consulted then.
  std::optional<std::string> options;
  // Every other flag, in order, as given (no backing checker runs, so
  // nothing reads them).
  std::vector<std::string> backing_flags;
};

// InvalidArgument (a usage error: kFsckUsage) for no device, more than one,
// -o without its argument, or --with-source with a repair.
absl::StatusOr<FsckArgs> ParseFsckArgs(std::span<const std::string> args);

// What CheckCacheDatabase found.
struct CacheReport {
  int status = kFsckOk;
  // One line each, in the order found, for the user.
  std::vector<std::string> lines;
};

// Checks the cache database at `path` (never creates it: no file, or a dangling
// symlink whose target directory exists, is nothing to check; a dangling
// symlink whose target directory is missing is kFsckOperational), following a
// symlink as the daemon does. In kRepair mode deletes the real files (leaving
// any symlink) when corrupt and the canonical path still names the locked
// inode. Status: kFsckOk; kFsckCorrected when deleted; kFsckUncorrected when
// corrupt and left (kReport, or an earlier mount lives) or newer schema;
// kFsckOperational when held (flock), unreadable, target directory missing,
// or a bad stored root or connection would cost records only the cache has.
[[nodiscard]] CacheReport CheckCacheDatabase(const std::string &path,
                                             FsckMode mode);

// fsck.dcfs, as a process: `words` are the arguments after argv[0]. Returns
// the exit status (fsck(8)'s).
int FsckMain(std::span<const std::string> words);

}  // namespace dcfs

#endif  // DCFS_FSCK_H_
