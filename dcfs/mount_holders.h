// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_HOLDERS_H_
#define DCFS_MOUNT_HOLDERS_H_

// Which programs keep a dead dcfs mount alive (row F3058). A mount detached
// with `umount -l` is in no mount table and an ordinary stat of a file on it
// fails with ENOTCONN, so lsof and fuser name nobody. The kernel still
// answers about it from its own caches, with no request to the daemon:
// statx with AT_STATX_DONT_SYNC and a mask of 0 returns the device of what a
// path names (fs/fuse/dir.c:fuse_update_get_attr takes the no-request branch;
// Linux v6.12 and v7.3-rc7). So /proc/PID/{fd/*,cwd,root}, magic links that
// the walk follows without a lookup in the filesystem, say whether the
// process has a file open, or the mount as its working or root directory.
// A mapping shows in /proc/PID/maps as the device of the user's file, in
// hex, also under passthrough (fs/proc/task_mmu.c:show_map_vma takes
// file_user_inode, v6.12, v6.18 and v7.3-rc7), and a mount namespace that
// still has the mount lists it in /proc/PID/mountinfo, in decimal. The mount
// is named by its connection's number (held_mounts.h): the minor of the
// device 0:N.
// Pinned: FindTheWriterTest.AfterAKill
// Pinned: FusectlFactsTest.MappingAfterUmountLAfterAKill
// Pinned: FusectlFactsTest.CwdAfterUmountLAfterATerm
// Pinned: FusectlFactsTest.AnotherNamespaceAfterATerm
//
// Nothing here fails the refusal that asks: what cannot be read is counted
// and said, and a program that exits meanwhile is no loss.

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

enum class Holding {
  kOpenFile,
  kMapping,
  kWorkingDirectory,
  kRootDirectory,
  kMountNamespace,
};

// A program that keeps a mount, with what it holds, in the order of Holding.
struct MountHolder {
  pid_t pid = 0;
  std::string name = {};  // /proc/PID/comm: chosen by the program
  std::vector<Holding> holds = {};
};

// How many programs the refusal names before it says how many more.
inline constexpr size_t kMostHoldersNamed = 10;

// Whether the /proc/PID/maps `line` is of a file on the device 0:`connection`.
// The device is two hex fields ("00:14" is minor 20), compared whole.
bool MapsLineIsOn(std::string_view line, uint32_t connection);

// Whether the /proc/PID/mountinfo `line` is of the mount whose device is
// 0:`connection` (decimal), compared whole.
bool MountinfoLineIs(std::string_view line, uint32_t connection);

// What a search of /proc found.
struct HolderSearch {
  // The programs, lowest pid first.
  std::vector<MountHolder> holders;
  // How many reads of /proc failed otherwise than by the program's ending
  // (ENOENT, ESRCH): a program may be missing from `holders`.
  size_t unread = 0;
};

// Where the kernel's procfs is mounted.
inline constexpr std::string_view kProcRoot = "/proc";

// The programs that hold any of the mounts of the FUSE connections
// `connections`, as the directory `proc_root` shows them: procfs (kProcRoot),
// or a directory of the same shape. The error is that the list of programs
// could not be read.
absl::StatusOr<HolderSearch> FindMountHolders(
    std::span<const uint32_t> connections, std::string_view proc_root);

// Text for a refusal, from its second line on, none of whose lines is
// empty: one line a program ("  PID 123 (name): an open file, its working
// directory"), the first `limit` of them, then how many more; or that none
// was found; then what this search cannot see.
std::string DescribeMountHolders(const HolderSearch &search, size_t limit);

// FindMountHolders and DescribeMountHolders (kMostHoldersNamed), or why
// nobody could be looked for.
std::string NameMountHolders(std::span<const uint32_t> connections,
                             std::string_view proc_root);

}  // namespace dcfs

#endif  // DCFS_MOUNT_HOLDERS_H_
