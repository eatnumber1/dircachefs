// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_XFSTESTS_MOUNT_COMMANDS_H_
#define TEST_QEMU_GUEST_XFSTESTS_MOUNT_COMMANDS_H_

// What the mount and umount of the xfstests image, which are before /bin's in
// its PATH, make of their arguments: xfstests knows no dcfs, and calls both as
// it does for a file system on a device. guest/xfstests_mount_main.cc and
// guest/xfstests_umount_main.cc are the programs. No syscalls here.

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

struct XfstestsMountCommand {
  std::vector<std::string> argv;
  // What the backing file system is to be mounted again with, which
  // mount.fuse.dcfs reads from $DCFS_XFSTESTS_TIMES
  // (guest/xfstests_mount_wrapper.cc). Empty if this mounts no dcfs.
  std::string times = {};
};

// The command for `mount ARGS...`. A mount of the type fuse.dcfs, dcfs or fuse
// (some tests give the bare FSTYP, which has no helper) is one of fuse.dcfs,
// with a cache database named after its source. Any other, and a remount, goes
// to mount(8) as it is.
//
// dcfs refuses the options of a native mount, as it makes none: nosuid, the
// access time ones (generic/003 and 120) and lazytime (generic/622) are the
// backing file system's, and go to `times`; without them that has relatime and
// diratime, what it was made with. `ro` is dcfs.ro.
XfstestsMountCommand XfstestsMountCommandFor(std::span<const std::string> args);

// The command for `umount ARGS...`, by the text of /proc/self/mountinfo. The
// source of a dcfs mount is a directory, which umount(8) takes for a mount
// point: the mount point is put in its place, unless it is one itself.
//
// `umount -c` finds the type fuse.dcfs in mountinfo, and so runs
// umount.fuse.dcfs, which returns when the daemon has exited. Without -c,
// umount(8) asks statfs(2), whose answer is fuse, and returns while the daemon
// still holds its cache database: generic/097 mounts again at once.
std::vector<std::string> XfstestsUmountCommand(
    std::span<const std::string> args, std::string_view mountinfo);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_XFSTESTS_MOUNT_COMMANDS_H_
